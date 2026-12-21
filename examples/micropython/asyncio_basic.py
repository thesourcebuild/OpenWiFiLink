"""
OpenWiFiLink with asyncio on MicroPython (Pico W, Pico 2 W, ESP32): the manager runs in its
own task, the application waits for the connection, and a probe checks that traffic flows,
so a link that stays "connected" without carrying traffic is rejoined and, after repeated
failures, the radio restarted.

On the board, next to this file: owlink.py (from ../../micropython/), and wifi_credentials.py
(copied from wifi_credentials.example.py, with your network and an HTTP server on your LAN to
probe, such as the router's web page). MicroPython 1.24 or later is recommended (see
README.md).
"""

import asyncio
import errno
import socket

import owlink

PROBE_EVERY_S = 30   # between traffic checks
PROBE_TIMEOUT_S = 5  # well below the link's recovery cycle
STATUS_EVERY_S = 30  # between status prints

connected = asyncio.Event()


def on_event(ev):
    """Log every event, and track the connection for the tasks that need it."""
    line = "WIFI %s" % owlink.EVENT_NAMES[ev.id]
    if ev.reason != owlink.NONE:
        line += " reason=%s" % owlink.REASON_NAMES[ev.reason]
    if ev.id == owlink.EVENT_FAILED:
        line += " code=%d retry_ms=%d" % (ev.raw, ev.retry_ms)
    print(line + " ssid=%s" % ev.ssid)
    if ev.id == owlink.EVENT_CONNECTED:
        connected.set()
    elif ev.id == owlink.EVENT_DISCONNECTED:
        connected.clear()


async def _http_head(stream):
    """Send a HEAD request and return the first line of the reply (b"" when the connection
    ends first)."""
    stream.write(b"HEAD / HTTP/1.0\r\n\r\n")
    await stream.drain()
    return await stream.readline()


async def probe_once(host, port):
    """True when the probe host answers an HTTP request in time: a request and its reply,
    not only a socket that became writable (a failed connect can be writable too). The
    socket is the example's own, closed on every path: a reply, a refusal, the timeout, or
    the task cancelled."""
    sock = None
    try:
        family, sock_type, protocol, _, addr = socket.getaddrinfo(
            host, port, socket.AF_INET, socket.SOCK_STREAM
        )[0]
        sock = socket.socket(family, sock_type, protocol)
        sock.setblocking(False)
        try:
            sock.connect(addr)
        except OSError as er:
            if er.errno != errno.EINPROGRESS:
                return False
        line = await asyncio.wait_for(_http_head(asyncio.StreamWriter(sock, {})),
                                      PROBE_TIMEOUT_S)
        return line.startswith(b"HTTP/")
    except (OSError, asyncio.TimeoutError):
        return False
    finally:
        if sock is not None:
            sock.close()


async def check_traffic(wifi, host, port):
    """Probe while connected, and report the result for the connection the probe started on:
    no traffic makes the manager rejoin; traffic after a failure ends the escalation."""
    failed = False
    while True:
        await connected.wait()
        number = wifi.status()["connection"]  # taken when the probe starts; 0 if not connected
        if number == 0:
            await asyncio.sleep_ms(100)  # not connected right now: wait for a connection
            continue
        if await probe_once(host, port):
            recorded = (not failed) or wifi.report_traffic_ok(number)
            if recorded:
                failed = False
        else:
            recorded = wifi.report_no_traffic(number)
            if recorded:
                failed = True
        if recorded:
            await asyncio.sleep(PROBE_EVERY_S)
        # Not recorded: the connection changed during the probe; probe the new one at once


async def main():
    import network
    from wifi_credentials import PROBE_IP, PROBE_PORT, WIFI_PASSWORD, WIFI_SSID

    wlan = network.WLAN(network.STA_IF)
    wlan.active(True)  # the boot bring-up, before link_for()
    wifi = owlink.OWLink(owlink.link_for(wlan), WIFI_SSID, WIFI_PASSWORD)
    wifi.set_event_cb(on_event)
    wifi.start()
    asyncio.create_task(owlink.run(wifi))  # the only poller from here on
    asyncio.create_task(check_traffic(wifi, PROBE_IP, PROBE_PORT))
    while True:
        await asyncio.sleep(STATUS_EVERY_S)
        for line in owlink.status_lines(wifi):
            print(line)


if __name__ == "__main__":
    asyncio.run(main())
