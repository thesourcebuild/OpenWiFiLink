"""
Provisioning for MicroPython: the twin of the C owlink_prov (src/extensions/provisioning/).

A person gives the board its network from a phone (the board's access point and a setup page)
or from a computer (Improv Wi-Fi over the serial port). The board tries the network first and
saves it only when it joins. The states, tries, merge, events, Improv packets and pages are the
C's, byte for byte; docs/provisioning.md describes them.

    store = owlink_store.Store(owlink_store.FileBackend())
    d = store.data
    wifi = None
    if d is not None:
        wifi = OWLink(link, networks=d.networks, **(d.config or app_config))
        wifi.start()
    prov = Prov(link, wifi=wifi, networks=d.networks if d else None, config=app_config,
                store=store, ap_password="setup-1234")
    if wifi is None:
        prov.start()                        # nothing saved: a session at once
    while True:
        a = prov.wifi.poll() if prov.wifi else 1000
        b = prov.poll()                     # right after the manager's poll, on every pass
        ...                                 # wait at most min(a, b)

MicroPython has no lock: call everything from the task that polls. MicroPython's drivers
can't keep the access point while the station joins, so it stops for every try, and its links
can't scan without blocking, so there is no network list.
"""

import os
import sys
import time

import owlink

try:
    import select as _select_default
    import socket as _socket_default
except ImportError:
    _select_default = None
    _socket_default = None

VERSION = "0.15.0"

# The handler's states, a session's reasons, a try's failures, the events (the C's)
OFF, STOPPING, ACTIVE, TRYING, LINGER = range(5)
STATE_NAMES = ("OFF", "STOPPING", "ACTIVE", "TRYING", "LINGER")
REASON_NONE, REASON_APP, REASON_CANT_CONNECT = range(3)
FAIL_NONE, FAIL_JOIN, FAIL_TIMEOUT, FAIL_REFUSED, FAIL_ABANDONED = range(5)
(EVENT_STARTED, EVENT_TRYING, EVENT_SAVED, EVENT_CONNECTED, EVENT_FAILED,
 EVENT_STOPPED) = range(6)
EVENT_NAMES = ("STARTED", "TRYING", "SAVED", "CONNECTED", "FAILED", "STOPPED")

# The results events carry: the C owlink_result_t's names
OK = "OK"
ERR_CONFIG = "ERR_CONFIG"
ERR_STORAGE = "ERR_STORAGE"
ERR_PLATFORM = "ERR_PLATFORM"

# Improv
IMPROV_TYPE_STATE, IMPROV_TYPE_ERROR, IMPROV_TYPE_RPC, IMPROV_TYPE_RESULT = 1, 2, 3, 4
IMPROV_STATE_READY, IMPROV_STATE_PROVISIONING, IMPROV_STATE_PROVISIONED = 2, 3, 4
(IMPROV_ERROR_NONE, IMPROV_ERROR_INVALID, IMPROV_ERROR_UNKNOWN,
 IMPROV_ERROR_UNABLE) = range(4)
IMPROV_ERROR_OTHER = 0xFF
IMPROV_CMD_WIFI, IMPROV_CMD_STATE, IMPROV_CMD_INFO, IMPROV_CMD_SCAN = 1, 2, 3, 4
IN_MORE, IN_PACKET, IN_BAD = range(3)

# The setup page
WEB_GET, WEB_POST, WEB_OTHER = 1, 2, 3
REQ_MORE, REQ_DONE, REQ_BAD = range(3)
FORM_OK, FORM_BAD, FORM_LONG, FORM_NO_SSID = range(4)
(PAGE_SETUP, PAGE_STATUS, PAGE_FINAL, PAGE_REFUSED, PAGE_TO_STATUS, PAGE_TO_ROOT, PAGE_PORTAL,
 PAGE_BAD, PAGE_NOT_FOUND) = range(1, 10)
# Icons browsers ask for: a 404, since the redirect would send them the whole page again
_ICONS = (b"/favicon.ico", b"/apple-touch-icon.png", b"/apple-touch-icon-precomposed.png")
# The trace's names, as the C's
_STATE_NAMES = ("OFF", "STOPPING", "ACTIVE", "TRYING", "LINGER")
_PAGE_NAMES = ("none", "setup", "status", "final", "refused", "303 /status", "303 /", "302 portal",
               "400", "404")
OUT_NONE, OUT_TRYING, OUT_SAVED, OUT_UNSAVED, OUT_FAILED = range(5)

_MAGIC = b"IMPROV"
_PATH_MAX = 64
_HOST_MAX = 64
_LINE_MAX = 256
_BODY_MAX = 512
_INPUT_MAX = 300
_REPLY_MAX = 8
_UDP_MAX = 600
_SLOTS = 3
_CHUNK = 256
_IMPROV_TRY_MS = 28000
_REQUEST_MS = 5000
_RETRY_MS = 5000
_REFUSED_MS = 2000
_DELIVERY_MS = 1500
_FINAL_MS = 5000
_IDLE_MS = 1000
_IMPROV_MS = 250
_DEFAULT_NAME = "OpenWiFiLink"
_TRY_RETRIES = 3  # passing failures left to the manager's backoff, at most
# Failures that pass (cyw43's first join after boot, a lost association, no address in time)
_PASSING = (owlink.ASSOC_FAILED, owlink.CONNECT_FAILED, owlink.DHCP_TIMEOUT, owlink.LINK_LOST,
            owlink.DRIVER_ERROR)

# The access point's security values: cyw43's CYW43_AUTH_*, ESP-IDF's WIFI_AUTH_*
_RP2_WPA2, _ESP32_WPA2, _AUTH_OPEN = 0x00400004, 3, 0

_INTENT_NONE, _INTENT_STOP, _INTENT_TRY, _INTENT_GIVE_BACK, _INTENT_SWITCH = range(5)
_TRY_PAGE, _TRY_REQ = 1, 2
_SLOT_READ, _SLOT_SEND = 1, 2
_OUT_STATE, _OUT_ERROR, _OUT_RESULT, _OUT_SCAN_END = 1, 2, 3, 5
_NET_OK, _NET_BUSY, _NET_BAD, _NET_OPEN = range(4)
_EAGAIN = (11, 115)

# ---- Improv's packets ----


def improv_frame(ptype, data):
    """A packet of type ptype carrying data, written as "\\n" + packet + "\\n"."""
    packet = _MAGIC + bytes((1, ptype, len(data))) + bytes(data)
    return b"\n" + packet + bytes((sum(packet) & 0xFF,)) + b"\n"


def improv_result(cmd, strings):
    """An RPC result for cmd with its strings (str), framed."""
    body = b""
    for s in strings:
        b = s.encode()
        body += bytes((len(b),)) + b
    return improv_frame(IMPROV_TYPE_RESULT, bytes((cmd, len(body))) + body)


def improv_rssi(rssi):
    """The RSSI as text of at least 3 characters: -9 as "-09", 5 as "005"."""
    digits = str(abs(rssi))
    width = 2 if rssi < 0 else 3
    return ("-" if rssi < 0 else "") + "0" * (width - len(digits)) + digits


def improv_wifi(data):
    """Command 0x01's (ssid, password) as bytes, or None when the lengths don't fit, are too
    long, or either holds a NUL."""
    if len(data) < 1:
        return None
    sl = data[0]
    if sl > 32 or sl + 2 > len(data):
        return None
    pl = data[1 + sl]
    if pl > 64 or sl + pl + 2 != len(data):
        return None
    ssid, password = bytes(data[1:1 + sl]), bytes(data[2 + sl:2 + sl + pl])
    if 0 in ssid or 0 in password:
        return None
    return ssid, password


class ImprovParser:
    """Packets out of a byte stream: any byte that can't be the next one starts over, so log
    text and newlines pass."""

    def __init__(self):
        self.buf = bytearray()
        self.done = False

    def partial(self):
        return not self.done and len(self.buf) > 0

    def feed(self, byte):
        if self.done:
            self.buf = bytearray()
            self.done = False
        at = len(self.buf)
        if at < 6:
            fits = byte == _MAGIC[at]
        elif at == 6:
            fits = byte == 1
        elif at == 7:
            fits = IMPROV_TYPE_STATE <= byte <= IMPROV_TYPE_RESULT
        else:
            fits = True
        if not fits:
            self.buf = bytearray(b"I") if byte == _MAGIC[0] else bytearray()
            return IN_MORE
        self.buf.append(byte)
        n = len(self.buf)
        if n > 9 and n == 10 + self.buf[8]:
            self.done = True
            return IN_PACKET if sum(self.buf[:-1]) & 0xFF == self.buf[-1] else IN_BAD
        return IN_MORE

    def ptype(self):
        return self.buf[7]

    def rpc(self):
        """A complete command's (cmd, data) when its own length agrees, else None."""
        b = self.buf
        total = b[8]
        if not self.done or b[7] != IMPROV_TYPE_RPC or total < 2 or b[10] != total - 2:
            return None
        return b[9], bytes(b[11:9 + total])


# ---- The setup page: requests, the form, responses, DNS ----

_PH_METHOD, _PH_PATH, _PH_VERSION, _PH_NAME, _PH_VALUE, _PH_SKIP, _PH_BODY, _PH_DONE, \
    _PH_BAD = range(9)
_NAME_HOST, _NAME_LENGTH = 1, 2
_HOST_NAME = b"host"
_LENGTH_NAME = b"content-length"


class WebRequest:
    """An HTTP request read as a stream: the method, the path (64 bytes), Host (64) and
    Content-Length kept, only a POST's body buffered (512)."""

    def __init__(self):
        self.phase = _PH_METHOD
        self.method = 0
        self.method_text = b""
        self.path = b""
        self.path_long = False
        self.host = b""
        self.has_host = False
        self.host_long = False
        self.content_length = 0
        self.body = bytearray()
        self.line_len = 0
        self.name_len = 0
        self.name_match = 0
        self.which = 0
        self.value_started = False

    def _headers_end(self):
        if self.method == WEB_POST and self.content_length > _BODY_MAX:
            self.phase = _PH_BAD
        elif self.method == WEB_POST and self.content_length > 0:
            self.phase = _PH_BODY
        else:
            self.phase = _PH_DONE

    def _name(self, c):
        if c == 0x3A:  # ':'
            self.which = 0
            if self.name_match & _NAME_HOST and self.name_len == len(_HOST_NAME):
                self.which = _NAME_HOST
                self.has_host = True
                self.host = b""
                self.host_long = False
            elif self.name_match & _NAME_LENGTH and self.name_len == len(_LENGTH_NAME):
                self.which = _NAME_LENGTH
                self.content_length = 0
            self.value_started = False
            self.phase = _PH_VALUE if self.which else _PH_SKIP
            return
        lc = c + 32 if 0x41 <= c <= 0x5A else c
        if self.name_len >= len(_HOST_NAME) or lc != _HOST_NAME[self.name_len]:
            self.name_match &= ~_NAME_HOST
        if self.name_len >= len(_LENGTH_NAME) or lc != _LENGTH_NAME[self.name_len]:
            self.name_match &= ~_NAME_LENGTH
        if self.name_len < 255:
            self.name_len += 1

    def _value(self, c):
        space = c in (0x20, 0x09, 0x0D)
        if not self.value_started and space:
            return
        self.value_started = True
        if self.which == _NAME_HOST:
            if not space:
                if len(self.host) < _HOST_MAX:
                    self.host += bytes((c,))
                else:
                    self.host_long = True
        elif 0x30 <= c <= 0x39:
            if self.content_length <= 100000:
                self.content_length = self.content_length * 10 + (c - 0x30)
        elif not space:
            self.phase = _PH_BAD

    def _line_byte(self, c):
        if c == 0x0A:
            if self.phase == _PH_NAME:
                if self.name_len == 0:
                    self._headers_end()
            elif self.phase in (_PH_METHOD, _PH_PATH, _PH_VERSION):
                self.phase = (_PH_BAD if self.phase == _PH_METHOD or not self.method_text
                              else _PH_NAME)
            else:
                self.phase = _PH_NAME
            if self.phase in (_PH_NAME, _PH_BODY, _PH_DONE):
                self.line_len = 0
                self.name_len = 0
                self.name_match = _NAME_HOST | _NAME_LENGTH
            return
        self.line_len += 1
        if self.line_len > _LINE_MAX:
            self.phase = _PH_BAD
        elif self.phase == _PH_METHOD:
            if c == 0x20:
                self.method = (WEB_GET if self.method_text == b"GET" else
                               WEB_POST if self.method_text == b"POST" else WEB_OTHER)
                self.phase = _PH_PATH if self.method_text else _PH_BAD
            elif len(self.method_text) < 7:
                self.method_text += bytes((c,))
            else:
                self.phase = _PH_BAD
        elif self.phase == _PH_PATH:
            if c == 0x20:
                self.phase = _PH_VERSION
            elif c == 0x0D:
                pass  # HTTP/0.9: no version
            elif len(self.path) < _PATH_MAX:
                self.path += bytes((c,))
            else:
                self.path_long = True
        elif self.phase == _PH_NAME:
            if c != 0x0D:
                self._name(c)
        elif self.phase == _PH_VALUE:
            self._value(c)

    def feed(self, data):
        """Read data: (REQ_MORE, REQ_DONE or REQ_BAD, the bytes used)."""
        i = 0
        while i < len(data) and self.phase not in (_PH_DONE, _PH_BAD):
            if self.phase == _PH_BODY:
                self.body.append(data[i])
                if len(self.body) >= self.content_length:
                    self.phase = _PH_DONE
            else:
                self._line_byte(data[i])
            i += 1
        if self.phase == _PH_DONE:
            return REQ_DONE, i
        return (REQ_BAD if self.phase == _PH_BAD else REQ_MORE), i


def _hex_value(c):
    if 0x30 <= c <= 0x39:
        return c - 0x30
    if 0x61 <= c <= 0x66:
        return c - 0x61 + 10
    if 0x41 <= c <= 0x46:
        return c - 0x41 + 10
    return -1


def _form_decode(v, limit):
    out = bytearray()
    i = 0
    while i < len(v):
        c = v[i]
        if c == 0x2B:  # '+'
            c = 0x20
        elif c == 0x25:  # '%'
            hi = _hex_value(v[i + 1]) if i + 1 < len(v) else -1
            lo = _hex_value(v[i + 2]) if i + 2 < len(v) else -1
            if hi < 0 or lo < 0 or (hi == 0 and lo == 0):
                return FORM_BAD, bytes(out)
            c = (hi << 4) | lo
            i += 2
        if len(out) >= limit:
            return FORM_LONG, bytes(out)
        out.append(c)
        i += 1
    return FORM_OK, bytes(out)


def web_form(body):
    """An application/x-www-form-urlencoded body: (FORM_*, ssid, password) as bytes. ssid: the
    listed network chosen; none chosen: the typed "other", whose field only counts then."""
    ssid = password = other = b""
    other_outcome = FORM_OK
    at = 0
    body = bytes(body)
    while at < len(body):
        end = body.find(b"&", at)
        if end < 0:
            end = len(body)
        eq = body.find(b"=", at, end)
        if eq >= 0:
            name = body[at:eq]
            outcome = FORM_OK
            if name == b"ssid":
                outcome, ssid = _form_decode(body[eq + 1:end], 32)
            elif name == b"password":
                outcome, password = _form_decode(body[eq + 1:end], 64)
            elif name == b"other":
                other_outcome, other = _form_decode(body[eq + 1:end], 32)
            if outcome != FORM_OK:
                return outcome, b"", b""
        at = end + 1
    if not ssid:
        if other_outcome != FORM_OK:
            return other_outcome, b"", b""
        ssid = other
    if not ssid:
        return FORM_NO_SSID, ssid, password
    return FORM_OK, ssid, password


def html_escape(text):
    """Text for HTML: & < > " ' escaped."""
    return (text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")
            .replace('"', "&quot;").replace("'", "&#39;"))


def _ip_text(ip):
    return "%d.%d.%d.%d" % tuple(ip)


_CSS = (":root{color-scheme:light dark;--a:#2563eb;--l:#d1d5db;--c:#fff;--g:#f3f4f6;"
        "--t:#6b7280}@media(prefers-color-scheme:dark){:root{--a:#60a5fa;--l:#4b5563;"
        "--c:#1f2937;--g:#111827;--t:#9ca3af}}*{box-sizing:border-box}"
        "body{margin:0;padding:1rem;background:var(--g);"
        'font:16px/1.4 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}'
        "main{max-width:26rem;margin:0 auto;padding:1.25rem;border-radius:1rem;"
        "background:var(--c);box-shadow:0 4px 16px #0002}h1{margin:0 0 .5rem;font-size:1.4rem}"
        ".m{color:var(--t);font-size:.9rem}"
        "label{display:block;margin-top:.9rem;font-size:.9rem;font-weight:600}"
        "label.m{font-weight:400}"
        "select,input[name=other],input[name=password]{display:block;width:100%;"
        "margin-top:.35rem;padding:.7rem;border:1px solid var(--l);border-radius:.7rem;"
        "background:none;color:inherit;font:inherit;font-weight:400}input[hidden]{display:none}"
        "button,.k{display:block;width:100%;margin-top:1rem;padding:.8rem;border:0;"
        "border-radius:.7rem;background:var(--a);color:#fff;font:inherit;font-weight:600;"
        "text-align:center;text-decoration:none}"
        ".k2{border:1px solid var(--l);background:none;color:var(--a)}"
        ".s{width:2.5rem;height:2.5rem;margin:1rem auto;border:.3rem solid var(--l);"
        "border-top-color:var(--a);border-radius:50%;animation:r 1s linear infinite}"
        "@keyframes r{to{transform:rotate(1turn)}}"
        ".i{margin:.5rem 0;font-size:2.5rem;text-align:center}.ok{color:#16a34a}"
        ".no{color:#dc2626}")
_TAIL = "</main></body></html>"
# While trying: /status fetched every 2 s (4 s at most each), the card replaced until the outcome
_POLL = ("</main><script>function p(){var c=new AbortController(),t=setTimeout(function(){"
         "c.abort()},4000);fetch('/status',{cache:'no-store',signal:c.signal}).then("
         "function(r){return r.text()}).then(function(h){var m=new DOMParser()."
         "parseFromString(h,'text/html').querySelector('main');clearTimeout(t);if(m){"
         "document.querySelector('main').innerHTML=m.innerHTML}if(!m||m.querySelector('.s')){"
         "setTimeout(p,2000)}}).catch(function(){clearTimeout(t);setTimeout(p,2000)})}"
         "setTimeout(p,2000)</script></body></html>")
_BARS = ("&#9602;", "&#9602;&#9604;", "&#9602;&#9604;&#9606;", "&#9602;&#9604;&#9606;&#9608;")


def _head(refresh):
    return ('<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">'
            '<meta name="viewport" content="width=device-width,initial-scale=1">' +
            ('<noscript><meta http-equiv="refresh" content="2"></noscript>' if refresh else "") +
            "<title>Wi-Fi setup</title><style>" + _CSS +
            "</style></head><body><main><h1>Wi-Fi setup</h1>")


def _option(ssid, rssi, is_open):
    """A network's choice: a lock or "open" and the signal's bars as text (no markup there)."""
    level = 3 if rssi >= -55 else 2 if rssi >= -65 else 1 if rssi >= -75 else 0
    e = html_escape(ssid)
    return ('<option value="' + e + '">' + e +
            (" &middot; open &middot; " if is_open else " &middot; &#128274; &middot; ") +
            _BARS[level] + "</option>")


def _setup_body(nets):
    s = _head(False)
    if nets:
        s += ('<p class="m">Choose the network this device should join.</p>'
              '<form method="post" action="/save"><label>Network<select name="ssid" '
              "onchange=\"this.form.other.hidden=this.value!=''\">")
        for ssid, rssi, is_open in nets:
            s += _option(ssid, rssi, is_open)
        s += ('<option value="">Other network&hellip;</option></select></label>'
              '<input name="other" placeholder="Network name" maxlength="32" '
              'autocapitalize="none" autocomplete="off" hidden>')
    else:
        s += ('<p class="m">No networks found nearby: type the name of the network this '
              'device should join, or scan again.</p><form method="post" action="/save">'
              '<label>Network<input name="other" placeholder="Network name" '
              'maxlength="32" autocapitalize="none" autocomplete="off" required></label>')
    s += ('<label>Password<input name="password" type="password" maxlength="64" '
          'autocomplete="off" placeholder="Empty for an open network"></label>'
          '<label class="m"><input type="checkbox" onchange="this.form.password.type='
          "this.checked?'text':'password'\"> Show password</label>"
          '<button>Connect</button></form><a class="k k2" href="/scan">Scan again</a>')
    return s + _TAIL


def _status_body(outcome, ssid, sta_ip, why):
    s = _head(outcome == OUT_TRYING)
    if outcome == OUT_TRYING:
        return (s + '<div class="s"></div><p>Joining <b>' + html_escape(ssid) +
                '</b>&hellip;</p><p class="m">This takes up to half a minute.</p>' + _POLL)
    if outcome in (OUT_SAVED, OUT_UNSAVED):
        s += '<p class="i ok">&#10003;</p><p>Connected to <b>' + html_escape(ssid) + "</b>"
        if sta_ip is not None:
            s += " as " + _ip_text(sta_ip)
        s += ", and saved." if outcome == OUT_SAVED else ", but not saved."
        s += '</p><p class="m">This setup network closes shortly; you can close this page.</p>'
    elif outcome == OUT_FAILED:
        s += ('<p class="i no">&#10007;</p><p>Couldn\'t join <b>' + html_escape(ssid) +
              "</b>: " + html_escape(why or "failed") + '.</p><a class="k" href="/">Try again</a>')
    else:
        s += '<p>No network tried yet.</p><a class="k" href="/">Back</a>'
    return s + _TAIL


def web_response(kind, ip=(0, 0, 0, 0), port=80, nets=(), outcome=OUT_NONE, ssid="",
                 sta_ip=None, why=None):
    """A whole response (bytes): HTTP/1.0, Connection: close, its Content-Length. nets: (ssid,
    rssi_dbm, open) entries; sta_ip None: no address shown."""
    if kind == PAGE_SETUP:
        body = _setup_body(nets)
    elif kind == PAGE_STATUS:
        body = _status_body(outcome, ssid, sta_ip, why)
    elif kind == PAGE_FINAL:
        body = (_head(False) + '<div class="s"></div><p>Joining <b>' + html_escape(ssid) +
                '</b>.</p><p class="m">This setup network goes away now. If it comes back, the '
                "network didn't work: join it again.</p>" + _TAIL)
    elif kind == PAGE_REFUSED:
        body = (_head(False) + '<p class="i no">&#10007;</p><p>Not tried: ' +
                html_escape(why or "refused") + '.</p><a class="k" href="/">Back</a>' + _TAIL)
    elif kind == PAGE_BAD:
        body = "Bad request"
    else:
        body = ""
    body = body.encode()
    if kind in (PAGE_PORTAL, PAGE_TO_STATUS, PAGE_TO_ROOT):
        where = "/status" if kind == PAGE_TO_STATUS else "/"
        if kind == PAGE_PORTAL:
            where = "http://" + _ip_text(ip) + (":%d" % port if port != 80 else "") + where
        head = ("HTTP/1.0 302 Found\r\n" if kind == PAGE_PORTAL else
                "HTTP/1.0 303 See Other\r\n") + "Location: " + where + "\r\n"
    elif kind == PAGE_BAD:
        head = "HTTP/1.0 400 Bad Request\r\nContent-Type: text/plain\r\n"
    elif kind == PAGE_NOT_FOUND:
        head = "HTTP/1.0 404 Not Found\r\n"
    else:
        head = ("HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                "Cache-Control: no-store\r\n")
    head += "Connection: close\r\nContent-Length: %d\r\n\r\n" % len(body)
    return head.encode() + body


def web_dns(msg, ip):
    """The answer to a DNS query (bytes): an A query gets ip (TTL 60), other types no record;
    None for anything that isn't a query."""
    msg = bytearray(msg)
    n = len(msg)
    if n < 12 or msg[2] & 0x80 or msg[2] & 0x78 or (msg[4] == 0 and msg[5] == 0):
        return None
    at = 12
    while at < n and msg[at] != 0:
        if msg[at] > 63 or at - 12 >= 255:
            return None
        at += msg[at] + 1
    if at >= n or at + 5 > n:
        return None
    end = at + 5
    answer = msg[at + 1:end] == b"\x00\x01\x00\x01"
    if end + (16 if answer else 0) > _UDP_MAX:
        return None
    msg[2] = 0x84 | (msg[2] & 0x01)
    msg[3:12] = bytes((0, 0, 1, 0, 1 if answer else 0, 0, 0, 0, 0))
    out = bytes(msg[:end])
    if answer:
        out += bytes((0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 0x3C, 0, 4)) + bytes(ip)
    return out


# ---- The handler ----


class ProvEvent:
    """An event, raised from poll() only: id, reason (STARTED), ssid (TRYING to FAILED), fail,
    join_reason and raw (FAILED), result (FAILED's REFUSED, CONNECTED, STOPPED), saved."""

    def __init__(self, ev_id):
        self.id = ev_id
        self.reason = REASON_NONE
        self.ssid = None
        self.fail = FAIL_NONE
        self.join_reason = owlink.NONE
        self.raw = 0
        self.result = OK
        self.saved = False


def _blen(text):
    return len(text.encode())


def _default_chip():
    uname = getattr(os, "uname", None)
    if uname is None:
        return "unknown"
    machine = uname().machine.encode()[:48]
    while machine:
        try:
            return machine.decode()
        except UnicodeError:
            machine = machine[:-1]
    return "unknown"


def _text(raw):
    """UTF-8 bytes as str, or None."""
    try:
        return raw.decode()
    except UnicodeError:
        return None


def _parse_ip(text):
    try:
        ip = tuple(int(part) for part in text.split("."))
    except (AttributeError, ValueError):
        return None
    return ip if len(ip) == 4 and all(0 <= b <= 255 for b in ip) else None


def _is_again(e):
    return e.args and e.args[0] in _EAGAIN


class Prov:
    """The provisioning handler (the C owlink_prov_t): Prov(link, wifi=None, ...).

    link builds the manager when wifi is None (nothing saved; then networks is None) with
    config (OWLink's keywords), exposed as prov.wifi and handed to ready(wifi) once. With a
    manager, networks is the list it was given. store: an owlink_store.Store, or None.

    ap and sta: the WLANs (None: network.WLAN(AP_IF) / (STA_IF)); the access point's driver
    picks the platform (a CYW43: rp2; a WLAN with platform "esp32": the ESP32), else ValueError.
    serial: an object with any(), read(n) and write(b) (a machine.UART), or None for stdin and
    stdout (Ctrl-C is off while Improv is on: close() gives it back). ValueError for a
    configuration the C refuses."""

    def __init__(self, link, wifi=None, config=None, ready=None, store=None, networks=None,
                 ap_ssid=None, ap_password=None, ap_channel=0, web=True, improv=True,
                 cant_connect_ms=0, timeout_ms=0, try_timeout_ms=30000, ap_linger_ms=15000,
                 poll_period_ms=50, start_on_give_back=True, device_name=None,
                 firmware_name=None, firmware_version=None, url=None, chip=None, ap=None,
                 sta=None, platform=None, reset_sta_after_ap=None, serial=None, kbd_intr=None,
                 http_port=80, dns_port=53, now_ms=None, ticks_diff=None, socket_mod=None,
                 select_mod=None, trace=None):
        if link is None:
            raise ValueError("a link")
        self._trace = trace  # C's OWLINK_DEBUG_PROV_TRACE: a function given each line (print)
        self._why_not = None  # the last refused access point start's error, for the trace
        self._socket_mod = socket_mod if socket_mod is not None else _socket_default
        self._select_mod = select_mod if select_mod is not None else _select_default
        self._ap = None
        self._sta = sta
        self._rp2 = False
        if web:
            if self._socket_mod is None or self._select_mod is None:
                raise ValueError("the setup page needs socket and select")
            if ap is None:
                import network
                ap = network.WLAN(network.AP_IF)
            driver = type(ap).__name__
            if driver == "CYW43":
                self._rp2 = True
            elif not (driver == "WLAN" and (platform or sys.platform) == "esp32"):
                raise ValueError("no access point for the %s driver" % driver)
            self._ap = ap
        self._reset_sta = self._rp2 if reset_sta_after_ap is None else bool(reset_sta_after_ap)
        if (wifi is not None) != bool(networks):
            raise ValueError("a manager with the networks it was given, or neither")
        prev = list(owlink.check_networks(networks)) if networks else []
        chip = _default_chip() if chip is None else chip
        names = (firmware_name if firmware_name is not None else _DEFAULT_NAME,
                 firmware_version if firmware_version is not None else VERSION, chip,
                 device_name if device_name is not None else _DEFAULT_NAME)
        _check_values(ap_ssid, ap_password, ap_channel, web, improv, names, url,
                      poll_period_ms, try_timeout_ms, ap_linger_ms, timeout_ms, cant_connect_ms)
        self._now = now_ms if now_ms is not None else getattr(time, "ticks_ms")
        self._diff = ticks_diff if ticks_diff is not None else getattr(time, "ticks_diff")
        self._link = link
        self.wifi = wifi
        self._config = dict(config or {})
        self._ready = ready
        self._store = store
        self._prev = prev
        self._own = []
        self._ap_password = ap_password
        self._ap_channel = ap_channel
        self._web = web
        self._improv = improv
        self._cant_connect_ms = cant_connect_ms
        self._timeout_ms = timeout_ms
        self._try_timeout_ms = try_timeout_ms
        self._linger_ms = ap_linger_ms
        self._period = poll_period_ms
        self._start_on_give_back = start_on_give_back
        self._names = names
        self._url = url
        self._http_port = http_port
        self._dns_port = dns_port
        self._event_cb = None
        if ap_ssid is not None:
            self._ap_ssid = ap_ssid
        elif web:
            mac = self._sta_wlan().config("mac")
            self._ap_ssid = "OpenWiFiLink-%02X%02X" % (mac[4], mac[5])
        else:
            self._ap_ssid = ""
        # Improv's serial port: the application's, or stdin and stdout
        self._serial = serial
        self._stdin_poll = None
        self._kbd_intr = None
        if improv and serial is None:
            self._stdin_poll = self._select_mod.poll() if self._select_mod else None
            if self._stdin_poll is not None:
                self._stdin_poll.register(sys.stdin, self._select_mod.POLLIN)
            if kbd_intr is None:
                try:
                    import micropython
                    kbd_intr = micropython.kbd_intr
                except (ImportError, AttributeError):
                    kbd_intr = None
            self._kbd_intr = kbd_intr
            if kbd_intr is not None:
                kbd_intr(-1)  # 0x03 is Ctrl-C to the REPL
        self._state = OFF
        self._reason = REASON_NONE
        self._session_t0 = 0
        self._session_joined = False
        self._start_req = False
        self._stop_req = False
        self._kept_start = False
        self._intent = _INTENT_NONE
        self._reading_ok = False
        self._stopped = False
        self._mgr = (owlink.IDLE, False, 0, "", "", owlink.NONE, 0)
        self._cc_running = False
        self._cc_t0 = 0
        self._switch_pending = False
        self._cand = None
        self._try_t0 = 0
        self._try_limit = 0
        self._try_improv = False
        self._try_base = 0
        self._try_retries = 0
        self._try_phase = _TRY_REQ
        self._try_refused = None
        self._final_slot = -1
        self._final_t0 = 0
        self._final_ending = False
        self._final_end_t = 0
        self._ap_up = False
        self._ap_flag = False  # ap.active(True) called since the station's last reset (rp2)
        self._ap_retrying = False
        self._ap_retry_t0 = 0
        self._ap_ip = (0, 0, 0, 0)
        self._net_open = False
        self._listen = None
        self._udp = None
        self._poller = None
        self._slots = [None] * _SLOTS
        self._linger_t0 = 0
        self._outcome = OUT_NONE
        self._why = None
        self._sta_ip = None
        self._ssid = ""
        self._fail = FAIL_NONE
        self._fail_reason = owlink.NONE
        self._fail_raw = 0
        self._fail_result = OK
        self._saved = False
        self._store_result = OK
        self._input = bytearray()
        self._parser = ImprovParser()
        self._out = []
        self._reply_seq = 0
        self._refused = False
        self._refused_t0 = 0
        self._tail = b""
        self._read()

    # ---- API ----

    def start(self):
        """A session: nothing saved, or the application asks. Carried out by the next poll()."""
        self._start_req = True
        self._stop_req = False

    def stop(self):
        self._stop_req = True
        self._start_req = False

    def improv_input(self, data):
        """Bytes read from Improv's serial port (with a serial port of its own the poll reads
        it): copied, what doesn't fit the 300-byte buffer dropped."""
        if self._improv:
            room = _INPUT_MAX - len(self._input)
            self._input += bytes(data[:room])

    def set_event_cb(self, cb):
        """cb(event): a ProvEvent, from inside poll()."""
        self._event_cb = cb

    def status(self):
        return {"state": self._state, "reason": self._reason, "ssid": self._ssid,
                "fail": self._fail, "fail_reason": self._fail_reason,
                "fail_raw": self._fail_raw, "fail_result": self._fail_result,
                "saved": self._saved, "store_result": self._store_result, "scan_count": 0,
                "requests_owed": 0, "improv_state": self._improv_state()}

    def close(self):
        """The access point and the sockets down, Ctrl-C given back."""
        self._ap_down()
        if self._kbd_intr is not None:
            self._kbd_intr(3)
            self._kbd_intr = None

    def poll(self):
        """Carry out what is due; return the ms until it needs to run again. Call it right
        after the manager's poll(), on every pass."""
        now = self._now()
        was = self._state
        self._read()
        self._step(now)
        if self._switch_pending and self._reading_ok and self._mgr[0] != owlink.CONNECTED:
            self._switch_pending = False
            self._intent_switch()
        if self._net_open:
            self._web_step(now)
            self._dns_step()
        if self._improv:
            self._improv_step(now)
        if self._trace is not None and self._state != was:
            self._trace("PROV state: %s -> %s" % (_STATE_NAMES[was], _STATE_NAMES[self._state]))
        if (self._out and not self._refused) or self._start_req or self._stop_req:
            wait = 0
        elif self._state != OFF or self._refused:
            wait = self._period
        elif self._cc_running and self._cant_connect_ms:
            wait = min(self._cant_connect_ms - self._since(now, self._cc_t0), _IDLE_MS)
        else:
            wait = _IDLE_MS
        if self._improv and wait > _IMPROV_MS:
            wait = _IMPROV_MS
        return max(wait, 0)

    # ---- The manager ----

    def _since(self, now, t0):
        return self._diff(now, t0)

    def _intent_begin(self, intent):
        self._intent = intent
        self._reading_ok = False  # the reading came before these requests
        self._stopped = False

    def _intent_stop(self):
        self._intent_begin(_INTENT_STOP)
        if self.wifi is not None:
            self.wifi.stop()
            self.wifi.wake()

    def _intent_try(self):
        self._intent_begin(_INTENT_TRY)
        self._try_refused = None
        try:
            if self.wifi is None:
                self.wifi = owlink.OWLink(self._link, networks=[self._cand], now_ms=self._now,
                                          ticks_diff=self._diff, **self._config)
                if self._ready is not None:
                    self._ready(self.wifi)
            else:
                self.wifi.set_networks([self._cand])
        except (ValueError, TypeError):
            self._try_refused = ERR_CONFIG
            return
        self.wifi.start()
        self.wifi.wake()

    def _intent_give_back(self):
        if not self._prev:
            self._intent_stop()
            return
        self._intent_begin(_INTENT_GIVE_BACK)
        self.wifi.set_networks(self._prev)
        if self._start_on_give_back:
            self.wifi.start()
        self.wifi.wake()

    def _intent_switch(self):
        self._intent_begin(_INTENT_SWITCH)
        self.wifi.set_networks(self._own)
        self.wifi.wake()

    def _read(self):
        if self.wifi is None:
            self._mgr = (owlink.IDLE, False, 0, "", "", owlink.NONE, 0)
        else:
            st = self.wifi.status()
            self._mgr = (st["state"], st["network_change_pending"], st["counters"]["failures"],
                         st["ssid"], st["failure_ssid"], st["last_reason"], st["last_raw"])
        self._reading_ok = True

    def _is_stopped(self):
        return self._intent == _INTENT_STOP and self._reading_ok and self._mgr[0] == owlink.IDLE

    # ---- The access point and the sockets ----

    def _sta_wlan(self):
        if self._sta is None:
            import network
            self._sta = network.WLAN(network.STA_IF)
        return self._sta

    def _ap_start(self):
        kw = {"ssid": self._ap_ssid}
        if self._ap_password is not None:
            kw["key"] = self._ap_password
            kw["security"] = _RP2_WPA2 if self._rp2 else _ESP32_WPA2
        else:
            kw["security"] = _AUTH_OPEN
        if self._ap_channel:
            kw["channel"] = self._ap_channel
        try:
            if self._rp2:  # cyw43 stores the settings; active(True) brings them up
                self._ap.config(**kw)
                self._ap_flag = True
                self._ap.active(True)
            else:  # ESP-IDF refuses a configuration before the interface is enabled
                self._ap_flag = True
                self._ap.active(True)
                self._ap.config(**kw)
        except (OSError, ValueError, TypeError) as e:
            self._why_not = e
            return False
        return True

    def _ap_stop(self):
        try:
            self._ap.active(False)
        except OSError:
            pass
        if self._reset_sta and self._ap_flag:
            self._ap_flag = False  # cyw43_deinit() gives the station's netif back as the default
            sta = self._sta_wlan()
            sta.deinit()
            sta.active(True)

    def _ap_up_now(self):
        ok = self._ap_start()
        self._ap_up = True  # a refused start is undone too
        if not ok:
            self._trace_line("PROV ap: ap_start() refused (%r)" % (self._why_not,))
        else:
            ip = None
            try:
                ip = _parse_ip(self._ap.ifconfig()[0])
            except OSError as e:
                self._why_not = e
            ok = ip is not None and self._open(ip)
            if not ok:
                self._trace_line("PROV ap: open() refused on %s (%r)" % (
                    _ip_text(ip) if ip is not None else "no address", self._why_not))
            else:
                self._trace_line("PROV ap: up on channel %d" % self._ap_channel)
        if not ok:
            self._ap_down()
        return ok

    def _trace_line(self, line):
        if self._trace is not None:
            self._trace(line)

    def _ap_down(self):
        self._close()
        self._final_slot = -1
        if self._ap_up:
            self._ap_up = False
            self._ap_stop()

    def _open(self, ip):
        s = self._socket_mod
        addr = _ip_text(ip)
        listen = udp = None
        try:
            listen = s.socket(s.AF_INET, s.SOCK_STREAM)
            listen.setsockopt(s.SOL_SOCKET, s.SO_REUSEADDR, 1)
            listen.bind((addr, self._http_port))
            listen.listen(_SLOTS)
            listen.setblocking(False)
            udp = s.socket(s.AF_INET, s.SOCK_DGRAM)
            udp.bind((addr, self._dns_port))
            udp.setblocking(False)
        except OSError as e:
            self._why_not = e
            for sock in (listen, udp):
                if sock is not None:
                    sock.close()
            return False
        self._listen, self._udp = listen, udp
        self._poller = self._select_mod.poll()
        self._poller.register(listen, self._select_mod.POLLIN)
        self._poller.register(udp, self._select_mod.POLLIN)
        self._slots = [None] * _SLOTS
        self._ap_ip = ip
        self._net_open = True
        return True

    def _close(self):
        if not self._net_open:
            return
        self._net_open = False
        for slot in self._slots:
            if slot is not None:
                slot["sock"].close()
        self._slots = [None] * _SLOTS
        self._listen.close()
        self._udp.close()
        self._listen = self._udp = self._poller = None

    # ---- Sessions and tries ----

    def _emit(self, e):
        if self._event_cb is not None:
            self._event_cb(e)

    def _in_session(self):
        return self._reason != REASON_NONE

    def _out_add(self, kind, value, reply=0):
        if kind == _OUT_STATE and reply == 0 and self._out and self._out[-1][0] == _OUT_STATE \
                and self._out[-1][2] == 0:
            self._out[-1][1] = value  # a newer state replaces one not sent yet
        elif len(self._out) < _REPLY_MAX:
            self._out.append([kind, value, reply])

    def _improv_state(self):
        if self._state == TRYING:
            return IMPROV_STATE_PROVISIONING
        if self.wifi is not None and self._mgr[0] == owlink.CONNECTED:
            return IMPROV_STATE_PROVISIONED
        return IMPROV_STATE_READY

    def _session_begin(self, reason, now):
        self._state = STOPPING
        self._reason = reason
        self._session_t0 = now
        self._session_joined = False
        self._cc_running = False
        self._switch_pending = False  # its list is the previous list now
        self._ap_retrying = False
        self._intent_stop()
        e = ProvEvent(EVENT_STARTED)
        e.reason = reason
        self._emit(e)

    def _fail_event(self, fail, result):
        self._fail = fail
        self._fail_result = result
        self._fail_reason = self._mgr[5] if fail == FAIL_JOIN else owlink.NONE
        self._fail_raw = self._mgr[6] if fail == FAIL_JOIN else 0
        self._outcome = OUT_FAILED
        if fail == FAIL_JOIN:
            self._why = owlink.REASON_NAMES[self._mgr[5]]
        elif fail == FAIL_TIMEOUT:
            self._why = "not joined in time"
        elif fail == FAIL_REFUSED:
            self._why = result
        else:
            self._why = "setup ended"
        e = ProvEvent(EVENT_FAILED)
        e.ssid = self._ssid
        e.fail = fail
        e.join_reason = self._fail_reason
        e.raw = self._fail_raw
        e.result = result
        self._emit(e)
        if self._try_improv:
            self._out_add(_OUT_ERROR, IMPROV_ERROR_UNABLE)
        self._out_add(_OUT_STATE, IMPROV_STATE_READY)

    def _session_end(self, result):
        abandoned = self._state == TRYING and not self._session_joined  # not its own end
        self._ap_down()
        self._ap_retrying = False
        if not self._session_joined:
            self._intent_give_back()
        self._state = OFF
        self._reason = REASON_NONE
        self._cc_running = False
        if abandoned:
            self._fail_event(FAIL_ABANDONED, OK)
        e = ProvEvent(EVENT_STOPPED)
        e.result = result
        self._emit(e)

    def _save(self):
        """The store read again, the candidate saved first with the stored networks and
        configuration, then read back: (the event's id, saved, the store's result)."""
        cand = self._cand
        self._own = [cand]
        if self._store is None:
            return EVENT_CONNECTED, False, OK
        try:
            loaded = self._store.reload()
        except OSError:
            return EVENT_CONNECTED, False, ERR_STORAGE
        stored = loaded.networks if loaded is not None else []
        config = loaded.config if loaded is not None else {}
        merged = [cand] + [n for n in stored if n[0] != cand[0]]
        try:
            self._store.save(merged[:8], config or None)
        except OSError:
            return EVENT_CONNECTED, False, ERR_STORAGE
        except (ValueError, TypeError):
            return EVENT_CONNECTED, False, ERR_CONFIG
        try:
            again = self._store.reload()
        except OSError:
            again = None
        if again is not None:
            self._own = list(again.networks)
        return EVENT_SAVED, True, OK

    def _try_joined(self, now):
        info = self.wifi.info() if self.wifi is not None else {}
        self._sta_ip = _parse_ip(info.get("ip")) if info.get("ip") else None
        ev_id, saved, result = self._save()
        self._prev = list(self._own)
        self._switch_pending = True  # when the manager next leaves CONNECTED
        self._fail = FAIL_NONE
        self._saved = saved
        self._store_result = result
        self._outcome = OUT_SAVED if saved else OUT_UNSAVED
        self._cc_running = False
        e = ProvEvent(ev_id)
        e.ssid = self._ssid
        e.saved = saved
        e.result = result
        self._emit(e)
        self._out_add(_OUT_STATE, IMPROV_STATE_PROVISIONED)
        if self._try_improv:
            self._out_add(_OUT_RESULT, IMPROV_CMD_WIFI)
        if self._in_session():
            self._session_joined = True
            if self._ap_up:
                self._state = LINGER
                self._linger_t0 = now
            else:
                self._session_end(OK)
        else:
            self._state = OFF
            if self._kept_start:
                self._kept_start = False
                self._session_begin(REASON_APP, now)

    def _try_failed(self, fail, result, now):
        self._cc_running = False
        if self._in_session():
            self._intent_stop()  # held stopped until the session ends
            self._state = ACTIVE
            self._fail_event(fail, result)
        else:
            self._intent_give_back()
            self._state = OFF
            self._fail_event(fail, result)
            if self._kept_start:
                self._kept_start = False
                self._session_begin(REASON_APP, now)

    def _try_begin(self, slot, now):
        self._state = TRYING
        self._try_improv = slot < 0
        self._try_t0 = now
        self._try_limit = self._try_timeout_ms
        if self._try_improv and self._try_limit > _IMPROV_TRY_MS:
            self._try_limit = _IMPROV_TRY_MS
        self._try_base = self._mgr[2]
        self._try_retries = 0
        self._try_refused = None
        self._switch_pending = False  # its list is this try's previous list
        self._ap_retrying = False     # a try cancels the access point's retry
        self._cc_running = False
        self._ssid = self._cand[0]
        self._fail = FAIL_NONE
        self._outcome = OUT_TRYING
        self._final_ending = False
        if self._ap_up and slot >= 0:
            self._try_phase = _TRY_PAGE  # the final page first, then the access point goes
            self._final_slot = slot
            self._final_t0 = now
        else:
            if self._ap_up:
                self._ap_down()
            self._try_phase = _TRY_REQ
            self._intent_try()
        e = ProvEvent(EVENT_TRYING)
        e.ssid = self._ssid
        self._emit(e)
        self._out_add(_OUT_STATE, IMPROV_STATE_PROVISIONING)

    def _network(self, ssid, password, slot, now):
        """A network received (bytes): the try begins, or why not."""
        if self._state in (STOPPING, TRYING, LINGER) or self._mgr[1]:
            return _NET_BUSY
        s, p = _text(ssid), _text(password)
        if s is None or p is None:
            return _NET_BAD
        try:
            cand = owlink.check_networks([(s, p or None)])[0]
        except ValueError:
            return _NET_BAD
        if cand[1] is None and getattr(self._link, "no_open_networks", False):
            return _NET_OPEN
        self._cand = cand
        self._try_begin(slot, now)
        return _NET_OK

    # ---- The states ----

    def _timed_out(self, now):
        return self._timeout_ms > 0 and self._since(now, self._session_t0) >= self._timeout_ms

    def _active(self, stopped, now):
        if self._web and not self._ap_up and stopped:
            if self._ap_up_now():
                self._ap_retrying = False
            elif not self._ap_retrying:
                self._ap_retrying = True
                self._ap_retry_t0 = now
            elif self._since(now, self._ap_retry_t0) >= _RETRY_MS:
                self._session_end(ERR_PLATFORM)

    def _trying(self, now):
        if self._try_phase == _TRY_PAGE:
            delivered = self._final_ending and \
                self._since(now, self._final_end_t) >= _DELIVERY_MS
            if delivered or self._since(now, self._final_t0) >= _FINAL_MS:
                self._ap_down()
                self._try_phase = _TRY_REQ
                self._intent_try()
        state, ncp, failures, ssid, failure_ssid = self._mgr[:5]
        settled = (self._try_phase == _TRY_REQ and self._intent == _INTENT_TRY and
                   self._reading_ok and not ncp)
        if self._state != TRYING:
            return
        if self._try_refused is not None:
            self._try_failed(FAIL_REFUSED, self._try_refused, now)
        elif settled and state == owlink.CONNECTED and ssid == self._cand[0]:
            self._try_joined(now)
        elif settled and failures != self._try_base and failure_ssid == self._cand[0]:
            if self._mgr[5] in _PASSING and self._try_retries < self._retries_allowed():
                self._try_retries += 1  # left to the manager: it joins again after its backoff
                self._try_base = failures
            else:
                self._try_failed(FAIL_JOIN, OK, now)
        elif self._since(now, self._try_t0) >= self._try_limit:
            self._try_failed(FAIL_TIMEOUT, OK, now)

    def _retries_allowed(self):
        """3 at most, and fewer failures in all than the manager's restart_after_failures (each
        counted), since its radio restart ends the access point."""
        restart = self.wifi.restart_after_failures if self.wifi is not None else 5
        return min(_TRY_RETRIES, restart - 1) if restart else _TRY_RETRIES

    def _off(self, start, now):
        if start:
            self._session_begin(REASON_APP, now)
        elif self._cant_connect_ms and self._reading_ok:
            state = self._mgr[0]
            if self.wifi is not None and state not in (owlink.IDLE, owlink.CONNECTED):
                if not self._cc_running:
                    self._cc_running = True
                    self._cc_t0 = now
                elif self._since(now, self._cc_t0) >= self._cant_connect_ms:
                    self._session_begin(REASON_CANT_CONNECT, now)
            else:
                self._cc_running = False

    def _step(self, now):
        start, stop = self._start_req, self._stop_req
        self._start_req = self._stop_req = False
        stopped = self._is_stopped()
        # A reading that isn't IDLE while the manager counted as stopped: the stop again
        if self._in_session() and self._stopped and self._intent == _INTENT_STOP and \
                self._reading_ok and self._mgr[0] != owlink.IDLE:
            self._intent_stop()
        if self._reading_ok:
            self._stopped = stopped
        if self._state == OFF:
            if stop:
                self._kept_start = False
            self._off(start, now)
        elif self._state == TRYING:
            if not self._in_session():
                self._kept_start = (self._kept_start or start) and not stop
                self._trying(now)
            elif stop or self._timed_out(now):
                self._session_end(OK)
            else:
                self._trying(now)
        elif self._state == LINGER:
            if start:
                self._session_end(OK)
                self._session_begin(REASON_APP, now)
            elif stop or self._since(now, self._linger_t0) >= self._linger_ms:
                self._session_end(OK)
        elif stop or self._timed_out(now):
            self._session_end(OK)
        else:
            if self._state == STOPPING and stopped:
                self._state = ACTIVE
            if self._state == ACTIVE:
                self._active(stopped, now)

    # ---- The setup page and DNS ----

    def _host_ours(self, req):
        if not req.has_host:
            return True
        host = req.host.split(b":")[0]
        return not req.host_long and host == _ip_text(self._ap_ip).encode()

    @staticmethod
    def _path_is(req, route):
        return not req.path_long and req.path.split(b"?")[0] == route

    def _form(self, i, now):
        outcome, ssid, password = web_form(self._slots[i]["req"].body)
        why = None
        kind = PAGE_REFUSED
        if outcome == FORM_BAD:
            why = "the form was malformed"
        elif outcome == FORM_LONG:
            why = "a field is too long"
        elif outcome == FORM_NO_SSID:
            why = "no network name"
        else:
            net = self._network(ssid, password, i, now)
            if net == _NET_BUSY:
                why = "busy: a network is being tried"
            elif net == _NET_BAD:
                why = "not a valid network"
            elif net == _NET_OPEN:
                why = "this device can't join an open network"
            elif self._state == TRYING and self._try_phase == _TRY_PAGE:
                return PAGE_FINAL, web_response(PAGE_FINAL, ssid=self._ssid)
            else:
                kind = PAGE_TO_STATUS
        return kind, web_response(kind, why=why)

    def _route(self, i, outcome, now):
        slot = self._slots[i]
        req = slot["req"]
        ip, port = self._ap_ip, self._http_port
        if outcome != REQ_DONE:
            kind = PAGE_BAD
        elif not self._host_ours(req):
            kind = PAGE_PORTAL
        elif req.method == WEB_POST and self._path_is(req, b"/save"):
            kind, data = self._form(i, now)
        elif req.method == WEB_GET and self._path_is(req, b"/"):
            kind = PAGE_SETUP
        elif req.method == WEB_GET and self._path_is(req, b"/status"):
            kind = PAGE_STATUS
        elif req.method == WEB_GET and self._path_is(req, b"/scan"):
            kind = PAGE_TO_ROOT
        elif req.method == WEB_GET and any(self._path_is(req, p) for p in _ICONS):
            kind = PAGE_NOT_FOUND
        else:
            kind = PAGE_PORTAL
        if kind == PAGE_STATUS:
            data = web_response(PAGE_STATUS, outcome=self._outcome, ssid=self._ssid,
                                sta_ip=self._sta_ip, why=self._why)
        elif kind in (PAGE_BAD, PAGE_SETUP, PAGE_TO_ROOT, PAGE_NOT_FOUND, PAGE_PORTAL):
            data = web_response(kind, ip, port)
        if self._trace is not None:
            self._trace("PROV web %d: %s %s host=%s -> %s" % (
                i, req.method_text.decode("utf-8", "replace"), req.path.decode("utf-8", "replace"),
                req.host.decode("utf-8", "replace") if req.has_host else "-", _PAGE_NAMES[kind]))
        slot["state"] = _SLOT_SEND
        slot["data"] = data
        slot["sent"] = 0
        slot["t0"] = now

    def _slot_end(self, i, now):
        slot = self._slots[i]
        self._slots[i] = None
        try:
            self._poller.unregister(slot["sock"])
        except (KeyError, ValueError, OSError):
            pass
        slot["sock"].close()
        if i == self._final_slot:
            self._final_ending = True
            self._final_end_t = now

    def _slot_read(self, i, now):
        slot = self._slots[i]
        outcome = REQ_MORE
        while outcome == REQ_MORE:
            try:
                data = slot["sock"].recv(_CHUNK)
            except OSError as e:
                if _is_again(e):
                    break
                data = b""
            if not data:
                self._slot_end(i, now)  # the connection ended
                return
            outcome, _ = slot["req"].feed(data)
        if outcome != REQ_MORE or self._since(now, slot["t0"]) >= _REQUEST_MS:
            self._route(i, REQ_DONE if outcome == REQ_DONE else REQ_BAD, now)

    def _slot_send(self, i, now):
        slot = self._slots[i]
        for _ in range(8):
            piece = slot["data"][slot["sent"]:slot["sent"] + _CHUNK]
            try:
                taken = slot["sock"].send(piece)
            except OSError as e:
                if not _is_again(e):
                    self._slot_end(i, now)
                    return
                taken = 0
            slot["sent"] += taken or 0
            if slot["sent"] >= len(slot["data"]):
                self._slot_end(i, now)
                return
            if not taken or taken < len(piece):
                break
        if self._since(now, slot["t0"]) >= _REQUEST_MS:
            if self._trace is not None:
                self._trace("PROV web %d: dropped, not taken in %d ms" % (i, _REQUEST_MS))
            self._slot_end(i, now)  # not taken in time: dropped

    def _web_step(self, now):
        ready = set()
        for sock, _ in self._poller.ipoll(0):
            ready.add(id(sock))
        if id(self._listen) in ready:
            for _ in range(_SLOTS):
                try:
                    conn, _ = self._listen.accept()
                except OSError:
                    break
                if None not in self._slots:
                    conn.close()
                    continue
                conn.setblocking(False)
                self._poller.register(conn, self._select_mod.POLLIN)
                self._slots[self._slots.index(None)] = {
                    "sock": conn, "state": _SLOT_READ, "req": WebRequest(), "t0": now,
                    "data": b"", "sent": 0}
        for i in range(_SLOTS):
            slot = self._slots[i]
            if slot is not None and slot["state"] == _SLOT_READ:
                self._slot_read(i, now)
            if not self._net_open:
                return
            slot = self._slots[i]
            if slot is not None and slot["state"] == _SLOT_SEND:
                self._slot_send(i, now)

    def _dns_step(self):
        for _ in range(8):
            try:
                data, addr = self._udp.recvfrom(_UDP_MAX)
            except OSError:
                return
            reply = web_dns(data, self._ap_ip)
            if reply is not None:
                try:
                    self._udp.sendto(reply, addr)
                except OSError:
                    pass

    # ---- Improv ----

    def _serial_read(self):
        room = _INPUT_MAX - len(self._input)
        if self._serial is not None:
            n = min(self._serial.any(), room)
            data = self._serial.read(n) if n > 0 else None
            if data:
                self._input += data
        elif self._stdin_poll is not None:
            while room > 0 and any(True for _ in self._stdin_poll.ipoll(0)):
                data = sys.stdin.buffer.read(1)
                if not data:
                    break
                self._input += data
                room -= 1

    def _serial_write(self, data):
        if self._serial is not None:
            n = self._serial.write(data)
        else:
            n = sys.stdout.buffer.write(data)
        return n or 0

    def _command(self, now):
        if self._parser.ptype() != IMPROV_TYPE_RPC:
            return  # not a command: ignored
        rpc = self._parser.rpc()
        if rpc is None:
            self._out_add(_OUT_ERROR, IMPROV_ERROR_INVALID)
            return
        cmd, data = rpc
        if self._trace is not None:
            self._trace("PROV improv: command 0x%02X" % cmd)
        self._reply_seq = 1 if self._reply_seq == 255 else self._reply_seq + 1
        reply = self._reply_seq
        self._out_add(_OUT_ERROR, IMPROV_ERROR_NONE, reply)
        if cmd == IMPROV_CMD_WIFI:
            got = improv_wifi(data)
            net = self._network(got[0], got[1], -1, now) if got else _NET_BAD
            if net == _NET_BUSY:
                self._out_add(_OUT_ERROR, IMPROV_ERROR_OTHER, reply)
            elif net == _NET_BAD:
                self._out_add(_OUT_ERROR, IMPROV_ERROR_INVALID, reply)
            elif net == _NET_OPEN:
                self._out_add(_OUT_ERROR, IMPROV_ERROR_UNABLE, reply)
        elif cmd == IMPROV_CMD_STATE:
            state = self._improv_state()
            self._out_add(_OUT_STATE, state, reply)
            if state == IMPROV_STATE_PROVISIONED:
                self._out_add(_OUT_RESULT, IMPROV_CMD_STATE, reply)
        elif cmd == IMPROV_CMD_INFO:
            self._out_add(_OUT_RESULT, IMPROV_CMD_INFO, reply)
        elif cmd == IMPROV_CMD_SCAN:
            self._out_add(_OUT_SCAN_END, IMPROV_CMD_SCAN, reply)  # no network list
        else:
            self._out_add(_OUT_ERROR, IMPROV_ERROR_UNKNOWN, reply)

    def _frame(self, entry):
        kind, value = entry[0], entry[1]
        if kind == _OUT_STATE:
            return improv_frame(IMPROV_TYPE_STATE, bytes((value,)))
        if kind == _OUT_ERROR:
            return improv_frame(IMPROV_TYPE_ERROR, bytes((value,)))
        if kind == _OUT_RESULT:
            if value == IMPROV_CMD_INFO:
                name, version, chip, device = self._names
                return improv_result(value, (name, version, chip, device))
            return improv_result(value, (self._url,) if self._url is not None else ())
        return improv_result(IMPROV_CMD_SCAN, ())

    def _pop(self, whole_reply):
        reply = self._out[0][2]
        rest = self._out[1:]
        if whole_reply and reply != 0:
            rest = [e for e in rest if e[2] != reply]
        self._out = rest
        self._tail = b""

    def _parse(self, now):
        used = 0
        while not self._out and used < len(self._input):
            r = self._parser.feed(self._input[used])
            used += 1
            if r == IN_PACKET:
                self._command(now)
            elif r == IN_BAD:
                self._out_add(_OUT_ERROR, IMPROV_ERROR_INVALID)
        if used:
            self._input = self._input[used:]

    def _improv_step(self, now):
        self._serial_read()
        self._parse(now)
        if self._out:  # at most one packet a poll; one refused for 2 s goes with its reply
            data = self._tail or self._frame(self._out[0])
            n = self._serial_write(data)
            if n >= len(data):
                self._refused = False
                self._pop(False)
            elif n > 0:
                self._refused = False
                self._tail = data[n:]
            elif not self._refused:
                self._refused = True
                self._refused_t0 = now
            elif self._since(now, self._refused_t0) >= _REFUSED_MS:
                self._refused = False
                self._pop(True)
        self._parse(now)  # a command left waiting behind the reply just finished


def _check_values(ap_ssid, ap_password, ap_channel, web, improv, names, url, poll_period_ms,
                  try_timeout_ms, ap_linger_ms, timeout_ms, cant_connect_ms):
    """The C's checks of the configuration's values (ValueError)."""
    if ap_ssid is not None and not 1 <= _blen(ap_ssid) <= 32:
        raise ValueError("ap_ssid: 1 to 32 bytes")
    if ap_password is not None and not 8 <= _blen(ap_password) <= 63:
        raise ValueError("ap_password: None (open) or 8 to 63 bytes")
    if not 0 <= ap_channel <= 13:
        raise ValueError("ap_channel: 0 (the platform's) to 13")
    if improv:
        if any(_blen(text) > 48 for text in names) or (url is not None and _blen(url) > 128):
            raise ValueError("device_name, firmware_name, firmware_version and chip: at most "
                             "48 bytes; url at most 128")
        if url is not None and _blen(url) == 7:
            raise ValueError("url: not 7 bytes (a length byte of 10 the browser drops)")
        if 6 + sum(_blen(text) for text in names) == 10:
            raise ValueError("device info of 10 bytes (a length byte the browser drops)")
    if not web and not improv:
        raise ValueError("a way in: web or improv")
    if not 10 <= poll_period_ms <= 1000:
        raise ValueError("poll_period_ms: 10 to 1000")
    if not 5000 <= try_timeout_ms <= 300000:
        raise ValueError("try_timeout_ms: 5000 to 300000")
    if not 0 <= ap_linger_ms <= 60000:
        raise ValueError("ap_linger_ms: 0 to 60000")
    if timeout_ms and not 30000 <= timeout_ms <= 86400000:
        raise ValueError("timeout_ms: 0 (none) or 30000 to 86400000")
    if cant_connect_ms and not 10000 <= cant_connect_ms <= 86400000:
        raise ValueError("cant_connect_ms: 0 (off) or 10000 to 86400000")
    if cant_connect_ms and (not timeout_ms or (web and ap_password is None)):
        raise ValueError("cant_connect_ms needs timeout_ms and, with web, ap_password")
