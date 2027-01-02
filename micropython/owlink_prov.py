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

MicroPython has no lock: call everything from the task that polls. ap_with_sta (the Pico W's
default) keeps the access point up while the station joins, so the page shows the result; the
access point then holds lwIP's default route, so the station reaches only its own subnet until
the session ends, and its end resets the station (a reconnect of a few seconds). The ESP32
stops it for every try by default (its access point can't be set to 20 MHz from MicroPython,
which a router needed). The access point starts on the station's channel at its last connection
this boot; without one, scan=True (MicroPython's blocking scan, about 0.7 s on the Pico W: at a
session's start, after "Scan again", for Improv's 0x04) gives the page's list and the channel.
It stays put when the board rejoins the network it was last connected to, or joins a 20 MHz
router on the scan's channel; it moves at the join next to a 40 MHz router with no kept channel
(the Pico W's scan gives the centre channel), for another network, for a router that changed
channel, and with the scan off and no kept channel (set ap_channel to the router's then).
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
 EVENT_STOPPED, EVENT_VALUES, EVENT_NETWORKS) = range(8)
EVENT_NAMES = ("STARTED", "TRYING", "SAVED", "CONNECTED", "FAILED", "STOPPED", "VALUES",
               "NETWORKS")

# The results events carry: the C owlink_result_t's names
OK = "OK"
ERR_CONFIG = "ERR_CONFIG"
ERR_STORAGE = "ERR_STORAGE"
ERR_PLATFORM = "ERR_PLATFORM"
ERR_STALE = "ERR_STALE"
ERR_NO_ENTRY = "ERR_NO_ENTRY"
ERR_NETWORKS = "ERR_NETWORKS"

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
 PAGE_BAD, PAGE_NOT_FOUND, PAGE_CONFIRM) = range(1, 11)
# Icons browsers ask for: a 404, since the redirect would send them the whole page again
_ICONS = (b"/favicon.ico", b"/apple-touch-icon.png", b"/apple-touch-icon-precomposed.png")
# The trace's names, as the C's
_STATE_NAMES = ("OFF", "STOPPING", "ACTIVE", "TRYING", "LINGER")
_PAGE_NAMES = ("none", "setup", "status", "final", "refused", "303 /status", "303 /", "302 portal",
               "400", "404", "confirm")
OUT_NONE, OUT_TRYING, OUT_SAVED, OUT_UNSAVED, OUT_FAILED, OUT_SETTINGS = range(6)
F_BUTTONS, F_FIELDS, F_SAVE = 0x01, 0x02, 0x04          # the setup page's parts
ACT_UP, ACT_DOWN, ACT_FORGET, ACT_CLEAR = range(1, 5)   # the network actions
_ACT_SAVE = 9
FIELD_TEXT, FIELD_PASSWORD, FIELD_NUMBER, FIELD_CHECKBOX = range(4)
FIELDS_MAX = 6
BODY_MAX = 512 + 192 * FIELDS_MAX
# The page's texts: the C owlink_prov_text_t's order; Prov(strings={name: text}) replaces any
TEXT_NAMES = ("lang", "intro", "none_found", "network", "other", "network_name", "password",
              "password_hint", "show_password", "open", "connect", "save_settings", "scan_again",
              "saved_networks", "up", "down", "forget", "forget_all", "more_before",
              "more_after", "joining_before", "joining_after", "takes", "connected_before",
              "as", "saved", "unsaved", "closes", "failed_before", "try_again", "nothing_yet",
              "back", "settings_saved", "final_after", "goes_away", "not_tried", "not_saved",
              "confirm", "erase", "malformed", "too_long", "no_name", "trying", "busy",
              "not_valid", "no_open", "timeout", "ended", "list_changed", "required",
              "field_long", "digits", "not_text", "store_failed")
(TEXT_LANG, TEXT_INTRO, TEXT_NONE_FOUND, TEXT_NETWORK, TEXT_OTHER, TEXT_NETWORK_NAME,
 TEXT_PASSWORD, TEXT_PASSWORD_HINT, TEXT_SHOW_PASSWORD, TEXT_OPEN, TEXT_CONNECT,
 TEXT_SAVE_SETTINGS, TEXT_SCAN_AGAIN, TEXT_SAVED_NETWORKS, TEXT_UP, TEXT_DOWN, TEXT_FORGET,
 TEXT_FORGET_ALL, TEXT_MORE_BEFORE, TEXT_MORE_AFTER, TEXT_JOINING_BEFORE, TEXT_JOINING_AFTER,
 TEXT_TAKES, TEXT_CONNECTED_BEFORE, TEXT_AS, TEXT_SAVED, TEXT_UNSAVED, TEXT_CLOSES,
 TEXT_FAILED_BEFORE, TEXT_TRY_AGAIN, TEXT_NOTHING_YET, TEXT_BACK, TEXT_SETTINGS_SAVED,
 TEXT_FINAL_AFTER, TEXT_GOES_AWAY, TEXT_NOT_TRIED, TEXT_NOT_SAVED, TEXT_CONFIRM, TEXT_ERASE,
 TEXT_MALFORMED, TEXT_TOO_LONG, TEXT_NO_NAME, TEXT_TRYING, TEXT_BUSY, TEXT_NOT_VALID,
 TEXT_NO_OPEN, TEXT_TIMEOUT, TEXT_ENDED, TEXT_LIST_CHANGED, TEXT_REQUIRED, TEXT_FIELD_LONG,
 TEXT_DIGITS, TEXT_NOT_TEXT, TEXT_STORE_FAILED, TEXT_COUNT) = range(55)
ENGLISH = (
    "en", "Choose the network this device should join.",
    "No networks found nearby: type the name of the network this device should join, or scan "
    "again.", "Network", "Other network\u2026", "Network name", "Password",
    "Empty for an open network", "Show password", "open", "Connect", "Save settings",
    "Scan again", "Saved networks", "Up", "Down", "Forget", "Forget all", "and ", " more",
    "Joining ", "\u2026", "This takes up to half a minute.", "Connected to ", " as ",
    ", and saved.", ", but not saved.",
    "This setup network closes shortly; you can close this page.", "Couldn't join ",
    "Try again", "No network tried yet.", "Back", "Settings saved.", ".",
    "This setup network goes away now. If it comes back, the network didn't work: join it "
    "again.", "Not tried: ", "Not saved: ",
    "This erases every saved network, the configuration and the settings.", "Erase",
    "the form was malformed", "a field is too long", "no network name",
    "busy: a network is being tried", "busy, try again", "not a valid network",
    "this device can't join an open network", "not joined in time", "setup ended",
    "the list changed", "required", "too long", "digits only", "not valid text",
    "the store failed")

_MAGIC = b"IMPROV"
_PATH_MAX = 64
_HOST_MAX = 64
_LINE_MAX = 256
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
_SLOT_READ, _SLOT_SEND, _SLOT_WAIT = 1, 2, 4
_IDLE_CONN_MS = 10000  # a connection that sends nothing
_SETTINGS_MS = 5000    # the least linger after Save settings
_LIST_MAX = 4          # the saved names the page shows (the C store's default limit)
_OUT_STATE, _OUT_ERROR, _OUT_RESULT, _OUT_SCAN, _OUT_SCAN_END = 1, 2, 3, 4, 5
_SCAN_MS = 10000          # a scan's limit; Improv 0x04's wait (the C's OWLINK_PROV_SCAN_MS)
_SCAN_KEEP = 16           # the C ports' scan buffer (OWLINK_PICO_W_SCAN_MAX, _ESP_IDF_)
_SCAN_MAX = 16            # the page's list (the C's OWLINK_PROV_SCAN_MAX)
_LINGER_MOVED_MS = 30000  # the linger once the access point changed channel
_NET_OK, _NET_BUSY, _NET_BAD, _NET_OPEN, _NET_WAIT = range(5)
_EDIT_NONE, _EDIT_FIRST, _EDIT_MOVE, _EDIT_FORGET = range(4)  # owlink_store's EDIT_*
_VALUE_MAX = 63
_KEY_CHARS = "abcdefghijklmnopqrstuvwxyz0123456789_"
_CSS_CHARS = "#()%,. 0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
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
    Content-Length kept, only a POST's body buffered (BODY_MAX; a longer one is read to its
    end, not kept, and marked body_long)."""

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
        self.body_long = False
        self.body_seen = 0
        self.line_len = 0
        self.name_len = 0
        self.name_match = 0
        self.which = 0
        self.value_started = False

    def _headers_end(self):
        if self.method == WEB_POST and self.content_length > 0:
            self.phase = _PH_BODY
            self.body_long = self.content_length > BODY_MAX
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
                if not self.body_long:
                    self.body.append(data[i])
                self.body_seen += 1
                if self.body_seen >= self.content_length:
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


def web_field(body, name, limit):
    """The field name (bytes) of a form body, decoded: (FORM_OK, FORM_BAD or FORM_LONG, the value
    as bytes, whether it was there). The first of the same name counts."""
    body = bytes(body)
    at = 0
    while at < len(body):
        end = body.find(b"&", at)
        if end < 0:
            end = len(body)
        eq = body.find(b"=", at, end)
        if eq >= 0 and body[at:eq] == name:
            outcome, value = _form_decode(body[eq + 1:end], limit)
            return outcome, value, True
        at = end + 1
    return FORM_OK, b"", False


def web_number(text, limit):
    """text (bytes) as a number: 1 to 10 ASCII digits, leading zeros allowed, at most limit (the
    C owlink_web_number(), byte by byte); None otherwise."""
    if not 1 <= len(text) <= 10:
        return None
    v = 0
    for c in text:
        if not 0x30 <= c <= 0x39:
            return None
        v = v * 10 + (c - 0x30)
    return v if v <= limit else None


def html_escape(text):
    """Text for HTML: & < > " ' escaped."""
    return (text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")
            .replace('"', "&quot;").replace("'", "&#39;"))


def _ip_text(ip):
    return "%d.%d.%d.%d" % tuple(ip)


class WebSite:
    """What every page shares (the C owlink_web_site_t): the texts (the English ones, or
    strings' by name), the title, the accents, the logo, the fields (dicts) with each one's live
    value (str or None), and the network forms' per-boot token."""

    def __init__(self, strings=None, title=None, accent=None, accent_dark=None, logo_svg=None,
                 fields=(), values=None, tok=0):
        self.texts = list(ENGLISH)
        for name, text in (strings or {}).items():
            if text is not None:
                self.texts[TEXT_NAMES.index(name)] = text
        self.title = title
        self.accent = accent
        self.accent_dark = accent_dark
        self.logo_svg = logo_svg
        self.fields = list(fields)
        self.values = list(values) if values is not None else [None] * len(self.fields)
        self.tok = tok


_DEFAULT_SITE = WebSite()

_CSS_A = (";--l:#d1d5db;--c:#fff;--g:#f3f4f6;--t:#6b7280}@media(prefers-color-scheme:dark){"
          ":root{--a:")
_CSS_B = (";--l:#4b5563;--c:#1f2937;--g:#111827;--t:#9ca3af}}*{box-sizing:border-box}"
          "body{margin:0;padding:1rem;background:var(--g);"
          'font:16px/1.4 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}'
          "main{max-width:26rem;margin:0 auto;padding:1.25rem;border-radius:1rem;"
          "background:var(--c);box-shadow:0 4px 16px #0002}h1{margin:0 0 .5rem;font-size:1.4rem}"
          ".m{color:var(--t);font-size:.9rem}"
          "label{display:block;margin-top:.9rem;font-size:.9rem;font-weight:600}"
          "label.m{font-weight:400}"
          "select,input:not([type=checkbox]){display:block;width:100%;"
          "margin-top:.35rem;padding:.7rem;border:1px solid var(--l);border-radius:.7rem;"
          "background:none;color:inherit;font:inherit;font-weight:400}input[hidden]{display:none}"
          "button,.k{display:block;width:100%;margin-top:1rem;padding:.8rem;border:0;"
          "border-radius:.7rem;background:var(--a);color:#fff;font:inherit;font-weight:600;"
          "text-align:center;text-decoration:none}"
          ".k2{border:1px solid var(--l);background:none;color:var(--a)}"
          "ul.n{list-style:none;margin:.4rem 0 0;padding:0}"
          "ul.n li{padding:.35rem 0;border-top:1px solid var(--l)}"
          "ul.n form{display:flex;align-items:center;gap:.4rem}"
          "ul.n span{flex:1;overflow-wrap:anywhere}"
          "ul.n button{width:auto;margin:0;padding:.35rem .6rem;font-size:.85rem}"
          ".logo{text-align:center}.logo svg{max-width:100%;max-height:4rem}"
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
_BARS = ("▂", "▂▄", "▂▄▆", "▂▄▆█")
_DOT = " · "


def _t(site, text_id):
    return html_escape(site.texts[text_id])


def _title(site):
    return html_escape(site.title if site.title is not None else "Wi-Fi setup")


def _head(site, refresh):
    accent = site.accent if site.accent is not None else "#2563eb"
    dark = site.accent if site.accent is not None else "#60a5fa"
    if site.accent_dark is not None:
        dark = site.accent_dark
    return ('<!DOCTYPE html><html lang="' + _t(site, TEXT_LANG) + '"><head><meta charset="utf-8">'
            '<meta name="viewport" content="width=device-width,initial-scale=1">' +
            ('<noscript><meta http-equiv="refresh" content="2"></noscript>' if refresh else "") +
            "<title>" + _title(site) + "</title><style>:root{color-scheme:light dark;--a:" +
            accent + _CSS_A + dark + _CSS_B + "</style></head><body><main>" +
            ('<div class="logo">' + site.logo_svg + "</div>" if site.logo_svg is not None
             else "") + "<h1>" + _title(site) + "</h1>")


def _option(site, ssid, rssi, is_open):
    """A network's choice: a lock or "open" and the signal's bars as text (no markup there)."""
    level = 3 if rssi >= -55 else 2 if rssi >= -65 else 1 if rssi >= -75 else 0
    e = html_escape(ssid)
    return ('<option value="' + e + '">' + e + _DOT +
            (_t(site, TEXT_OPEN) if is_open else "\U0001f512") + _DOT + _BARS[level] +
            "</option>")


def _hidden(name, value):
    return '<input type="hidden" name="' + name + '" value="%d">' % value


def _saved_body(site, saved, saved_more, seq, buttons):
    s = '<p class="m">' + _t(site, TEXT_SAVED_NETWORKS) + '</p><ul class="n">'
    n = len(saved)
    for i, ssid in enumerate(saved):
        if buttons:
            s += ('<li><form method="post" action="/networks"><span>' + html_escape(ssid) +
                  "</span>" + _hidden("i", i) + _hidden("seq", seq) + _hidden("tok", site.tok))
            if i > 0:
                s += '<button name="action" value="up">' + _t(site, TEXT_UP) + "</button>"
            if i + 1 < n:
                s += '<button name="action" value="down">' + _t(site, TEXT_DOWN) + "</button>"
            s += ('<button name="action" value="forget">' + _t(site, TEXT_FORGET) +
                  "</button></form></li>")
        else:
            s += "<li><span>" + html_escape(ssid) + "</span></li>"
    if saved_more > 0:
        s += ('<li class="m">' + _t(site, TEXT_MORE_BEFORE) + "%d" % saved_more +
              _t(site, TEXT_MORE_AFTER) + "</li>")
    s += "</ul>"
    if buttons:
        s += ('<form method="post" action="/networks">'
              '<input type="hidden" name="action" value="clear">' + _hidden("tok", site.tok) +
              '<button class="k2">' + _t(site, TEXT_FORGET_ALL) + "</button></form>")
    return s


def _fields_body(site):
    s = ""
    for i, f in enumerate(site.fields[:FIELDS_MAX]):
        label = html_escape(f["label"] if f.get("label") is not None else f["key"])
        value = site.values[i] if i < len(site.values) else None
        if f["type"] == FIELD_CHECKBOX:
            s += ('<label class="m"><input type="checkbox" name="f%d" value="1"' % i +
                  (" checked" if value == "1" else "") + "> " + label + "</label>")
            continue
        s += ("<label>" + label + '<input name="f%d"' % i +
              (' type="password"' if f["type"] == FIELD_PASSWORD else ' type="text"'))
        if f["type"] == FIELD_NUMBER:
            s += ' inputmode="numeric" pattern="[0-9]*"'
        s += ' maxlength="%d"' % f["max_len"]
        if value is not None and f["type"] != FIELD_PASSWORD:
            s += ' value="' + html_escape(value) + '"'
        if f.get("placeholder") is not None:
            s += ' placeholder="' + html_escape(f["placeholder"]) + '"'
        if f.get("required") and (f["type"] != FIELD_PASSWORD or value is None):
            s += " required"
        s += ' autocomplete="off"></label>'
    return s


def _setup_body(site, nets, saved, saved_more, seq, flags):
    s = _head(site, False)
    if saved:
        s += _saved_body(site, saved, saved_more, seq, bool(flags & F_BUTTONS))
    if nets:
        s += ('<p class="m">' + _t(site, TEXT_INTRO) + '</p><form method="post" action="/save">'
              "<label>" + _t(site, TEXT_NETWORK) +
              "<select name=\"ssid\" onchange=\"this.form.other.hidden=this.value!=''\">")
        for ssid, rssi, is_open in nets:
            s += _option(site, ssid, rssi, is_open)
        s += ('<option value="">' + _t(site, TEXT_OTHER) + '</option></select></label>'
              '<input name="other" placeholder="' + _t(site, TEXT_NETWORK_NAME) +
              '" maxlength="32" autocapitalize="none" autocomplete="off" hidden>')
    else:
        s += ('<p class="m">' + _t(site, TEXT_NONE_FOUND) + '</p><form method="post" '
              'action="/save"><label>' + _t(site, TEXT_NETWORK) + '<input name="other" '
              'placeholder="' + _t(site, TEXT_NETWORK_NAME) + '" maxlength="32" '
              'autocapitalize="none" autocomplete="off" required></label>')
    s += ("<label>" + _t(site, TEXT_PASSWORD) + '<input name="password" type="password" '
          'maxlength="64" autocomplete="off" placeholder="' + _t(site, TEXT_PASSWORD_HINT) +
          '"></label><label class="m"><input type="checkbox" onchange="this.form.password.'
          "type=this.checked?'text':'password'\"> " + _t(site, TEXT_SHOW_PASSWORD) + "</label>")
    if flags & F_FIELDS:
        s += _fields_body(site)
    s += "<button>" + _t(site, TEXT_CONNECT) + "</button>"
    if flags & F_SAVE:
        s += ('<button class="k2" name="save" value="1" formnovalidate>' +
              _t(site, TEXT_SAVE_SETTINGS) + "</button>")
    return (s + '</form><a class="k k2" href="/scan">' + _t(site, TEXT_SCAN_AGAIN) + "</a>" +
            _TAIL)


def _why(site, why_id, why, fallback):
    if 0 < why_id < TEXT_COUNT:
        return _t(site, why_id)
    return html_escape(why if why is not None else fallback)


def _status_body(site, outcome, ssid, sta_ip, why, why_id):
    s = _head(site, outcome == OUT_TRYING)
    if outcome == OUT_TRYING:
        return (s + '<div class="s"></div><p>' + _t(site, TEXT_JOINING_BEFORE) + "<b>" +
                html_escape(ssid) + "</b>" + _t(site, TEXT_JOINING_AFTER) + '</p><p class="m">' +
                _t(site, TEXT_TAKES) + "</p>" + _POLL)
    if outcome in (OUT_SAVED, OUT_UNSAVED):
        s += ('<p class="i ok">✓</p><p>' + _t(site, TEXT_CONNECTED_BEFORE) + "<b>" +
              html_escape(ssid) + "</b>")
        if sta_ip is not None:
            s += _t(site, TEXT_AS) + _ip_text(sta_ip)
        s += _t(site, TEXT_SAVED if outcome == OUT_SAVED else TEXT_UNSAVED)
        s += '</p><p class="m">' + _t(site, TEXT_CLOSES) + "</p>"
    elif outcome == OUT_FAILED:
        s += ('<p class="i no">✗</p><p>' + _t(site, TEXT_FAILED_BEFORE) + "<b>" +
              html_escape(ssid) + "</b>: " + _why(site, why_id, why, "failed") +
              '.</p><a class="k" href="/">' + _t(site, TEXT_TRY_AGAIN) + "</a>")
    elif outcome == OUT_SETTINGS:
        s += ('<p class="i ok">✓</p><p>' + _t(site, TEXT_SETTINGS_SAVED) +
              '</p><p class="m">' + _t(site, TEXT_CLOSES) + "</p>")
    else:
        s += ("<p>" + _t(site, TEXT_NOTHING_YET) + '</p><a class="k" href="/">' +
              _t(site, TEXT_BACK) + "</a>")
    return s + _TAIL


def _refused_body(site, lead, why, why_id, field):
    s = (_head(site, False) + '<p class="i no">✗</p><p>' +
         _t(site, TEXT_NOT_SAVED if lead == TEXT_NOT_SAVED else TEXT_NOT_TRIED))
    if 0 < field <= len(site.fields):
        f = site.fields[field - 1]
        s += html_escape(f["label"] if f.get("label") is not None else f["key"]) + ": "
    return (s + _why(site, why_id, why, "refused") + '.</p><a class="k" href="/">' +
            _t(site, TEXT_BACK) + "</a>" + _TAIL)


def _confirm_body(site, action, row, seq):
    s = (_head(site, False) + "<p>" + _t(site, TEXT_CONFIRM) + '</p><form method="post" '
         'action="/networks"><input type="hidden" name="action" value="' +
         ("forget" if action == ACT_FORGET else "clear") + '">')
    if action == ACT_FORGET:
        s += _hidden("i", row) + _hidden("seq", seq)
    return (s + _hidden("tok", site.tok) + '<input type="hidden" name="confirm" value="1">'
            "<button>" + _t(site, TEXT_ERASE) + '</button></form><a class="k k2" href="/">' +
            _t(site, TEXT_BACK) + "</a>" + _TAIL)


def web_response(kind, ip=(0, 0, 0, 0), port=80, nets=(), outcome=OUT_NONE, ssid="",
                 sta_ip=None, why=None, site=None, saved=(), saved_more=0, seq=0, flags=0,
                 action=0, row=0, why_id=0, lead=0, field=0):
    """A whole response (bytes): HTTP/1.0, Connection: close, its Content-Length, as the C
    owlink_web_response() writes it. nets: (ssid, rssi_dbm, open) entries; sta_ip None: no
    address shown; site: a WebSite (None: the built-in page); saved: the saved list's SSIDs;
    why_id a TEXT_* (0: why); field the field a refusal is about, plus 1 (0: none)."""
    site = site if site is not None else _DEFAULT_SITE
    if kind == PAGE_SETUP:
        body = _setup_body(site, nets, saved, saved_more, seq, flags)
    elif kind == PAGE_STATUS:
        body = _status_body(site, outcome, ssid, sta_ip, why, why_id)
    elif kind == PAGE_FINAL:
        body = (_head(site, False) + '<div class="s"></div><p>' +
                _t(site, TEXT_JOINING_BEFORE) + "<b>" + html_escape(ssid) + "</b>" +
                _t(site, TEXT_FINAL_AFTER) + '</p><p class="m">' + _t(site, TEXT_GOES_AWAY) +
                "</p>" + _TAIL)
    elif kind == PAGE_REFUSED:
        body = _refused_body(site, lead, why, why_id, field)
    elif kind == PAGE_CONFIRM:
        body = _confirm_body(site, action, row, seq)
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
    stdout (Ctrl-C is off while Improv is on: close() gives it back). ap_with_sta (None: True on
    CYW43, False on the ESP32): the access point kept while the station joins. scan: True for
    MicroPython's blocking scan (the page's list), False for none. ValueError for a
    configuration the C refuses."""

    def __init__(self, link, wifi=None, config=None, ready=None, store=None, networks=None,
                 ap_ssid=None, ap_password=None, ap_channel=0, web=True, improv=True,
                 cant_connect_ms=0, timeout_ms=0, try_timeout_ms=30000, ap_linger_ms=15000,
                 poll_period_ms=50, start_on_give_back=True, device_name=None,
                 firmware_name=None, firmware_version=None, url=None, chip=None, ap=None,
                 sta=None, platform=None, reset_sta_after_ap=None, serial=None, kbd_intr=None,
                 http_port=80, dns_port=53, now_ms=None, ticks_diff=None, socket_mod=None,
                 select_mod=None, trace=None, fields=None, check=None, page_title=None,
                 accent=None, accent_dark=None, logo_svg=None, strings=None, ap_with_sta=None,
                 scan=False):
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
        # The access point kept while the station joins (the C ports' ap_with_sta): CYW43 by
        # default; the ESP32 not (its 40 MHz access point, see the module's notes)
        self._ap_with_sta = self._rp2 if ap_with_sta is None else bool(ap_with_sta)
        self._scan_on = bool(scan)  # MicroPython's blocking scan, or none
        self._nets = []             # the page's list: (ssid, rssi, open, channel), strongest first
        self._scan_want = False     # a scan asked for
        self._scan_waiting = False  # an Improv 0x04 waiting for it
        self._scan_wait_t0 = 0
        self._ap_wait_scan = False  # the access point waiting for the session's first scan
        self._ap_chan = 0           # the channel the access point started on (0: the default)
        self._conn_chan = 0         # the station's channel at its last connection this boot
        self._conn_seen = False     # the last reading was CONNECTED
        if (wifi is not None) != bool(networks):
            raise ValueError("a manager with the networks it was given, or neither")
        prev = list(owlink.check_networks(networks)) if networks else []
        chip = _default_chip() if chip is None else chip
        names = (firmware_name if firmware_name is not None else _DEFAULT_NAME,
                 firmware_version if firmware_version is not None else VERSION, chip,
                 device_name if device_name is not None else _DEFAULT_NAME)
        _check_values(ap_ssid, ap_password, ap_channel, web, improv, names, url,
                      poll_period_ms, try_timeout_ms, ap_linger_ms, timeout_ms, cant_connect_ms)
        fields = _check_page(fields, page_title, accent, accent_dark, logo_svg, strings)
        self._now = now_ms if now_ms is not None else getattr(time, "ticks_ms")
        self._diff = ticks_diff if ticks_diff is not None else getattr(time, "ticks_diff")
        self._link = link
        self.wifi = wifi
        self._config = dict(config or {})
        self._ready = ready
        self._store = store
        self._prev = prev            # the live list: given back, and shown
        self._live_stored = False    # it came from the store
        self._live_seq = None        # its record's sequence; None: the setup's, or empty
        self._mgr_unconfirmed = False  # no reading since the last list shows it taken
        self._fields = fields
        self._check = check
        self._values = []            # the live values, (key, value) pairs
        self._values_known = False
        self._try_fields = False
        self._try_values = [""] * len(fields)
        self._why_id = 0
        self._req = None             # the one request being read
        self._req_slot = -1
        self._req_next = 0
        self._linger_now = ap_linger_ms
        rand = self._config.get("rand32") or owlink._urandom32
        self._site = WebSite(strings=strings, title=page_title, accent=accent,
                             accent_dark=accent_dark, logo_svg=logo_svg, fields=fields,
                             tok=rand() & 0xFFFFFFFF)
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
        if self._store is not None:
            self._values_read()
            if self.wifi is not None:  # nothing is given to a manager that doesn't exist
                try:
                    data = self._store.reload()
                except OSError:
                    data = None
                if data is not None:
                    self._make_live(data)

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

    def value(self, key):
        """key's live value (the store's, as the page shows it): None when absent or unknown,
        "" empty."""
        return _value_of(self._values, key) if self._values_known else None

    def set_event_cb(self, cb):
        """cb(event): a ProvEvent, from inside poll()."""
        self._event_cb = cb

    def status(self):
        return {"state": self._state, "reason": self._reason, "ssid": self._ssid,
                "fail": self._fail, "fail_reason": self._fail_reason,
                "fail_raw": self._fail_raw, "fail_result": self._fail_result,
                "saved": self._saved, "store_result": self._store_result,
                "scan_count": len(self._nets), "requests_owed": 0,
                "improv_state": self._improv_state()}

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
        if self._scan_want:
            now = self._scan_step(now)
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
        self._mgr_unconfirmed = True
        self.wifi.start()
        self.wifi.wake()

    def _intent_give_back(self):
        if not self._prev:
            self._intent_stop()
            return
        self._intent_begin(_INTENT_GIVE_BACK)
        self.wifi.set_networks(self._prev)
        self._mgr_unconfirmed = True
        if self._start_on_give_back:
            self.wifi.start()
        self.wifi.wake()

    def _intent_switch(self):
        self._intent_begin(_INTENT_SWITCH)
        self.wifi.set_networks(self._prev)
        self._mgr_unconfirmed = True
        self.wifi.wake()

    def _intent_stop_set(self):
        """In a session, a new live list given to the stopped manager (a stop first)."""
        self._intent_begin(_INTENT_STOP)
        self.wifi.stop()
        self.wifi.wake()
        self.wifi.set_networks(self._prev)
        self._mgr_unconfirmed = True
        self.wifi.wake()

    def _give_live(self):
        if self._state == ACTIVE and self._prev and self.wifi is not None:
            self._intent_stop_set()

    def _read(self):
        if self.wifi is None:
            self._mgr = (owlink.IDLE, False, 0, "", "", owlink.NONE, 0)
        else:
            st = self.wifi.status()
            self._mgr = (st["state"], st["network_change_pending"], st["counters"]["failures"],
                         st["ssid"], st["failure_ssid"], st["last_reason"], st["last_raw"])
        self._reading_ok = True
        if not self._mgr[1]:
            self._mgr_unconfirmed = False  # the list last given is the manager's own now
        connected = self.wifi is not None and self._mgr[0] == owlink.CONNECTED
        if connected and not self._conn_seen:
            self._conn_chan = self._conn_channel()  # a connection's first reading: 0 without one
        self._conn_seen = connected

    def _conn_channel(self):
        """The station's channel from the manager's info, 1 to 14, where the access point stays
        up while it joins (the only use); 0 otherwise (MicroPython's ioctl status is ignored)."""
        if not self._ap_with_sta or self.wifi is None:
            return 0
        ch = self.wifi.info().get("channel")
        return ch if isinstance(ch, int) and 1 <= ch <= 14 else 0

    # ---- The lists and values ----

    def _make_live(self, data):
        self._prev = list(data.networks)
        self._live_stored = True
        self._live_seq = data.sequence

    def _refresh_site(self):
        self._site.values = [_value_of(self._values, f["key"]) if self._values_known else None
                             for f in self._fields]

    def _values_read(self):
        result, values = self._store.read_values()
        self._values = values if result == OK else []
        self._values_known = result in (OK, ERR_NO_ENTRY)
        self._refresh_site()

    def _values_clear(self):
        self._values = []
        self._values_known = True
        self._refresh_site()

    def _fields_set(self):
        return [(f["key"], v) for f, v in zip(self._fields, self._try_values)
                if f["type"] != FIELD_PASSWORD or v]

    def _reload_live(self, empty):
        """After a refusal (STALE, a failed erase): the store read again; a record with another
        sequence is live (given to the manager, the values read); nothing stored leaves nothing
        live with empty, else the live list not from the store; a failure changes nothing."""
        try:
            data = self._store.reload()
        except OSError:
            return
        if data is not None:
            if self._live_seq is None or not self._live_stored or data.sequence != self._live_seq:
                self._make_live(data)
                self._give_live()
                self._values_read()
        else:
            if empty:
                self._prev = []
                self._live_stored = True
                self._live_seq = None
            else:
                self._live_stored = False
            self._values_clear()

    def _erase(self):
        try:
            self._store.erase()
            result = OK
        except OSError:
            result = ERR_STORAGE
        if result == OK:
            self._prev = []
            self._live_stored = True
            self._live_seq = None
            self._values_clear()
        else:
            self._reload_live(True)
        return result

    def _is_stopped(self):
        return self._intent == _INTENT_STOP and self._reading_ok and self._mgr[0] == owlink.IDLE

    # ---- The scan (scan=True: MicroPython's blocking scan) ----

    def _scan_request(self):
        if self._scan_on:
            self._scan_want = True

    def _scan_answer(self):
        """A waiting 0x04 answered from the list as it is."""
        if self._scan_waiting:
            self._scan_waiting = False
            self._out_add(_OUT_SCAN, IMPROV_CMD_SCAN)

    def _scan_drop(self):
        self._scan_want = False
        self._scan_answer()

    def _scan_step(self, now):
        """The C's prov_scan_step(): the scan once the manager reads stopped, no setup page is
        being sent and no 0x04 reply is queued; then the clock read again, each connection's
        moved on by the scan's time. The time to go on with."""
        sending = any(sl is not None and sl["state"] == _SLOT_SEND and
                      sl["page"].get("kind") == PAGE_SETUP for sl in self._slots)
        queued = any(e[0] == _OUT_SCAN for e in self._out)
        if not self._is_stopped() or sending or queued:
            return now
        t0 = self._now()
        nets = self._scan_run()
        later = self._now()
        if nets is not None and self._since(later, t0) < _SCAN_MS:
            self._nets = nets
        elif nets is not None:
            self._trace_line("PROV scan: over %d ms, its results left out" % _SCAN_MS)
        self._scan_want = False
        self._scan_answer()
        shift = self._since(later, now)
        for sl in self._slots:
            if sl is not None:
                sl["t0"] += shift  # no connection charged for the scan
        return later

    def _scan_run(self):
        """One blocking scan: the list, or None when it failed (the list then kept)."""
        sta = self._sta_wlan()
        cyw43 = self._rp2 or type(sta).__name__ == "CYW43"
        try:
            results = sta.scan()
        except (OSError, RuntimeError, MemoryError) as e:
            self._trace_line("PROV scan: failed (%r)" % (e,))
            return None
        if not cyw43 and not results:
            return None  # the ESP32 gives [] for a scan it couldn't start
        return _scan_list(results, not cyw43)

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
        self._ap_chan = self._choose_channel()
        if self._ap_chan:
            kw["channel"] = self._ap_chan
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

    def _choose_channel(self):
        """The C's prov_ap_channel(): the configured channel; else, where it stays up while the
        station joins, the station's at its last connection, else the list's strongest known
        network's, else its strongest; 0: default."""
        ch = self._ap_channel
        if ch == 0 and self._ap_with_sta and self._conn_chan:
            ch = self._conn_chan  # the station's own channel at its last connection: exact
        elif ch == 0 and self._ap_with_sta and self._nets:
            ch = self._nets[0][3]
            known = [n[0] for n in self._prev]
            for n in self._nets:
                if n[0] in known:
                    ch = n[3]
                    break
        return ch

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
                self._trace_line("PROV ap: up on channel %d" % self._ap_chan)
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
        self._req_slot = -1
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
        if not self._improv:
            return  # the C's prov_out: nothing queued without Improv
        if kind == _OUT_STATE and reply == 0 and self._out and self._out[-1][0] == _OUT_STATE \
                and self._out[-1][2] == 0:
            self._out[-1][1] = value  # a newer state replaces one not sent yet
        elif len(self._out) < _REPLY_MAX:
            self._out.append([kind, value, reply, 0])  # the last: a scan list's next entry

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
        self._ap_wait_scan = False
        self._nets = []  # no session shows an earlier one's networks
        self._scan_want = False
        if self._reading_ok and self.wifi is not None and self._mgr[0] == owlink.CONNECTED:
            ch = self._conn_channel()  # a roam may have moved it; none: the kept one stays
            if ch:
                self._conn_chan = ch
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
        self._why = None
        self._why_id = 0
        if fail == FAIL_JOIN:
            self._why = owlink.REASON_NAMES[self._mgr[5]]
        elif fail == FAIL_TIMEOUT:
            self._why_id = TEXT_TIMEOUT
        elif fail == FAIL_REFUSED:
            self._why = result
        else:
            self._why_id = TEXT_ENDED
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
        self._scan_drop()
        if abandoned:
            self._fail_event(FAIL_ABANDONED, OK)
        e = ProvEvent(EVENT_STOPPED)
        e.result = result
        self._emit(e)

    def _save(self):
        """The join saved: an edit putting the candidate first (with the page's values when its
        fields were decoded); when it fails, the candidate alone is live, as 0.15.0: (the
        event's id, saved, the store's result)."""
        cand = self._cand
        result = OK
        if self._store is not None:
            set_values, keep = (), ()
            if self._try_fields:
                set_values = self._fields_set()
                keep = [f["key"] for f in self._fields]
            result, data, values = self._store.edit(
                op=_EDIT_FIRST, net=(cand[0], cand[1]), bssid=cand[2], set_values=set_values,
                keep=keep, make_room=self._try_fields)
            if result == OK:
                self._make_live(data)
                self._values = values
                self._values_known = True
                self._refresh_site()
                return EVENT_SAVED, True, OK
        self._prev = [cand]
        self._live_stored = False
        self._live_seq = None
        return EVENT_CONNECTED, False, result

    def _try_joined(self, now):
        info = self.wifi.info() if self.wifi is not None else {}
        self._sta_ip = _parse_ip(info.get("ip")) if info.get("ip") else None
        ev_id, saved, result = self._save()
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
        if self._try_fields:
            e = ProvEvent(EVENT_VALUES)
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
                self._linger_now = self._linger_ms
                channel = info.get("channel")
                if 0 < self._linger_now < _LINGER_MOVED_MS and (
                        self._ap_chan == 0 or channel is None or channel != self._ap_chan):
                    # It moved to the station's channel: a phone may take a while to find it
                    self._linger_now = _LINGER_MOVED_MS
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
        self._try_fields = False  # the form sets it once this try began from a page with fields
        self._switch_pending = False  # its list is this try's previous list
        self._ap_retrying = False     # a try cancels the access point's retry
        self._ap_wait_scan = False    # and its wait for the scan
        self._cc_running = False
        self._scan_drop()
        self._ssid = self._cand[0]
        self._fail = FAIL_NONE
        self._outcome = OUT_TRYING
        self._final_ending = False
        if not self._ap_with_sta and self._ap_up and slot >= 0:
            self._try_phase = _TRY_PAGE  # the final page first, then the access point goes
            self._final_slot = slot
            self._final_t0 = now
        else:
            if not self._ap_with_sta and self._ap_up:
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
        if self._mgr_unconfirmed:
            return _NET_WAIT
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
        """Never while nothing can be given back (a board without a network stays reachable)."""
        return (self._timeout_ms > 0 and bool(self._prev) and
                self._since(now, self._session_t0) >= self._timeout_ms)

    def _active(self, stopped, now):
        if self._ap_wait_scan and not self._scan_want:
            self._ap_wait_scan = False  # scanned, failed or dropped: the list as it is
        if self._web and not self._ap_up and stopped and not self._ap_wait_scan:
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
            elif stop or self._since(now, self._linger_t0) >= self._linger_now:
                self._session_end(OK)
        elif stop or self._timed_out(now):
            self._session_end(OK)
        else:
            if self._state == STOPPING and stopped:
                self._state = ACTIVE
                self._scan_request()  # once, where the twin scans
                # Where it stays up while the station joins, the access point waits for it
                self._ap_wait_scan = (self._web and self._ap_with_sta and
                                      self._ap_channel == 0 and self._conn_chan == 0 and
                                      self._scan_want)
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

    def _refuse(self, page, lead, why_id=0, why=None, field=0):
        page.update(kind=PAGE_REFUSED, lead=lead, why_id=why_id, why=why, field=field)

    def _fields_shown(self):
        """The fields are on the page and decoded: a store, fields, the values known."""
        return self._store is not None and bool(self._fields) and self._values_known

    def _busy(self):
        return self._state != ACTIVE or self._mgr[1] or self._mgr_unconfirmed

    def _fields_decode(self, req):
        """The fields decoded into the try's values and checked in field order, then by check:
        (0, or the refusal's TEXT_* (TEXT_COUNT: the check's message), the field plus 1,
        the message)."""
        values = []
        fail = field = 0
        i = 0
        while fail == 0 and i < len(self._fields):
            f = self._fields[i]
            got, v, present = web_field(req.body, ("f%d" % i).encode(), _VALUE_MAX)
            stored = self._site.values[i]
            if got == FORM_BAD:
                fail = TEXT_MALFORMED
            elif got == FORM_LONG:
                fail, field = TEXT_FIELD_LONG, i + 1
            elif f["type"] == FIELD_CHECKBOX:
                if present and v != b"1":
                    fail = TEXT_MALFORMED
                v = b"1" if present else b"0"
            elif not owlink._utf8_ok(v):
                fail, field = TEXT_NOT_TEXT, i + 1
            elif len(v) > f["max_len"]:
                fail, field = TEXT_FIELD_LONG, i + 1
            elif f["type"] == FIELD_NUMBER and any(not 0x30 <= c <= 0x39 for c in v):
                fail, field = TEXT_DIGITS, i + 1
            elif f["required"] and not v and (f["type"] != FIELD_PASSWORD or stored is None):
                fail, field = TEXT_REQUIRED, i + 1
            text = v.decode() if owlink._utf8_ok(v) else ""
            self._try_values[i] = text
            if f["type"] == FIELD_PASSWORD and not v:
                values.append(stored if stored is not None else "")
            else:
                values.append(text)
            i += 1
        if fail == 0 and self._check is not None and self._fields:
            got = self._check(values)
            if got is not None:
                msg, index = got
                ok = type(index) is int and 0 <= index < len(self._fields)
                return TEXT_COUNT, (index + 1 if ok else 0), msg
        return fail, field, None

    def _settings(self, slot, page):
        lead = TEXT_NOT_SAVED
        if not self._fields_shown() or not self._live_stored or not self._prev:
            self._refuse(page, lead, TEXT_LIST_CHANGED)
        elif self._busy():
            self._refuse(page, lead, TEXT_BUSY)
        else:
            fail, field, why = self._fields_decode(self._req)
            if fail == TEXT_COUNT:
                self._refuse(page, lead, 0, why, field)
            elif fail:
                self._refuse(page, lead, fail, None, field)
            else:
                slot["act"] = _ACT_SAVE

    def _form(self, i, page, now):
        """POST /save: the network received (the busy check first), or Save settings."""
        req = self._req
        lead = TEXT_NOT_TRIED
        _, _, is_save = web_field(req.body, b"save", 1)
        if req.body_long:
            self._refuse(page, TEXT_NOT_SAVED if is_save else lead, TEXT_TOO_LONG)
        elif is_save:
            self._settings(self._slots[i], page)
        elif self._state in (STOPPING, TRYING, LINGER) or self._mgr[1]:
            self._refuse(page, lead, TEXT_TRYING)
        elif self._mgr_unconfirmed:
            self._refuse(page, lead, TEXT_BUSY)
        else:
            outcome, ssid, password = web_form(req.body)
            if outcome == FORM_BAD:
                self._refuse(page, lead, TEXT_MALFORMED)
            elif outcome == FORM_LONG:
                self._refuse(page, lead, TEXT_TOO_LONG)
            elif outcome == FORM_NO_SSID:
                self._refuse(page, lead, TEXT_NO_NAME)
            else:
                fail = field = 0
                why = None
                fields = self._fields_shown()
                if fields:
                    fail, field, why = self._fields_decode(req)
                if fail == TEXT_COUNT:
                    self._refuse(page, lead, 0, why, field)
                elif fail:
                    self._refuse(page, lead, fail, None, field)
                else:
                    net = self._network(ssid, password, i, now)
                    if net == _NET_BAD:
                        self._refuse(page, lead, TEXT_NOT_VALID)
                    elif net == _NET_OPEN:
                        self._refuse(page, lead, TEXT_NO_OPEN)
                    elif net in (_NET_BUSY, _NET_WAIT):
                        self._refuse(page, lead, TEXT_BUSY)
                    else:
                        self._try_fields = fields
                        if self._state == TRYING and self._try_phase == _TRY_PAGE:
                            page.update(kind=PAGE_FINAL, ssid=self._ssid)
                        else:
                            page["kind"] = PAGE_TO_STATUS

    def _number(self, req, name, limit):
        got, text, present = web_field(req.body, name, 11)
        return web_number(text, limit) if present and got == FORM_OK else None

    def _networks(self, slot, page):
        """POST /networks: the checks in their order; a confirmation, or the write marked."""
        req = self._req
        lead = TEXT_NOT_SAVED
        tok = None if req.body_long else self._number(req, b"tok", 0xFFFFFFFF)
        if req.body_long:
            self._refuse(page, lead, TEXT_TOO_LONG)
        elif tok is None or tok != self._site.tok:
            self._refuse(page, lead, TEXT_LIST_CHANGED)
        elif self._busy():
            self._refuse(page, lead, TEXT_BUSY)
        elif not self._live_stored or self._store is None:
            self._refuse(page, lead, TEXT_LIST_CHANGED)
        else:
            got_a, action, has_action = web_field(req.body, b"action", 7)
            got_c, confirm, has_confirm = web_field(req.body, b"confirm", 1)
            ok = (got_a == FORM_OK and has_action and got_c == FORM_OK and
                  (not has_confirm or confirm == b"1"))
            act, row, seq = 0, 0, 0
            if ok and action == b"clear":
                act = ACT_CLEAR
            elif ok:
                act = {b"up": ACT_UP, b"down": ACT_DOWN, b"forget": ACT_FORGET}.get(action, 0)
                row = self._number(req, b"i", 255)
                seq = self._number(req, b"seq", 0xFFFFFFFF)
                ok = act != 0 and row is not None and seq is not None and seq != 0
            if not ok:
                self._refuse(page, lead, TEXT_MALFORMED)
            elif not has_confirm and (act == ACT_CLEAR or
                                      (act == ACT_FORGET and len(self._prev) == 1)):
                page.update(kind=PAGE_CONFIRM, action=act, row=row, seq=seq)
            else:
                slot["act"], slot["act_i"], slot["act_seq"] = act, row, seq

    def _act_network(self, slot, page):
        act = slot["act"]
        if act == ACT_CLEAR:
            result = self._erase()
        else:
            i = slot["act_i"]
            j = ((i - 1) if act == ACT_UP else (i + 1)) & 0xFF
            op = _EDIT_FORGET if act == ACT_FORGET else _EDIT_MOVE
            result, data, _ = self._store.edit(sequence=slot["act_seq"], op=op, i=i, j=j)
            if result == OK:
                self._make_live(data)
                self._give_live()
            elif result == ERR_NETWORKS and act == ACT_FORGET:
                result = self._erase()  # the stored list has that one network: it erases
            elif result == ERR_STALE:
                self._reload_live(False)
        if result == OK:
            page["kind"] = PAGE_TO_ROOT
        else:
            self._refuse(page, TEXT_NOT_SAVED, TEXT_LIST_CHANGED
                         if result in (ERR_STALE, ERR_CONFIG) else TEXT_STORE_FAILED)
        e = ProvEvent(EVENT_NETWORKS)
        e.result = result
        self._emit(e)

    def _act_settings(self, page, now):
        keys = [f["key"] for f in self._fields]
        result, data, values = self._store.edit(set_values=self._fields_set(), keep=keys,
                                                make_room=True)
        if result == OK:
            self._values = values
            self._values_known = True
            self._refresh_site()
            self._make_live(data)
            self._give_live()
            self._saved = True
            self._store_result = OK
            self._outcome = OUT_SETTINGS
            page.update(kind=PAGE_STATUS, outcome=OUT_SETTINGS)
            self._state = LINGER
            self._session_joined = False  # the networks given back at its end
            self._linger_t0 = now
            self._linger_now = max(self._linger_ms, _SETTINGS_MS)
        else:
            self._refuse(page, TEXT_NOT_SAVED, TEXT_STORE_FAILED)
        e = ProvEvent(EVENT_VALUES)
        e.result = result
        self._emit(e)

    def _act(self, slot, now):
        """The write a routing marked, ACTIVE and not busy checked again first."""
        act = slot["act"]
        page = slot["page"]
        if not act:
            return
        if self._busy():
            self._refuse(page, TEXT_NOT_SAVED, TEXT_BUSY)
        elif act == _ACT_SAVE:
            self._act_settings(page, now)
        else:
            self._act_network(slot, page)
        slot["act"] = 0

    def _setup_page(self, page):
        shown = self._prev[:_LIST_MAX]
        flags = 0
        if (self._live_stored and self._live_seq is not None and self._prev and
                self._store is not None):
            flags |= F_BUTTONS
        if self._fields_shown():
            flags |= F_FIELDS
            if self._live_stored and self._prev:
                flags |= F_SAVE
        page.update(kind=PAGE_SETUP, nets=[n[:3] for n in self._nets],
                    saved=[n[0] for n in shown],
                    saved_more=len(self._prev) - len(shown), seq=self._live_seq or 0,
                    flags=flags)

    def _route(self, i, outcome, now):
        slot = self._slots[i]
        req = self._req
        page = {"kind": PAGE_PORTAL, "ip": self._ap_ip, "port": self._http_port,
                "site": self._site}
        slot["act"] = 0
        if outcome != REQ_DONE:
            page["kind"] = PAGE_BAD
        elif not self._host_ours(req):
            page["kind"] = PAGE_PORTAL
        elif req.method == WEB_POST and self._path_is(req, b"/save"):
            self._form(i, page, now)
        elif req.method == WEB_POST and self._path_is(req, b"/networks"):
            self._networks(slot, page)
        elif req.method == WEB_GET and self._path_is(req, b"/"):
            self._setup_page(page)
        elif req.method == WEB_GET and self._path_is(req, b"/status"):
            page.update(kind=PAGE_STATUS, outcome=self._outcome, ssid=self._ssid,
                        sta_ip=self._sta_ip, why=self._why, why_id=self._why_id)
        elif req.method == WEB_GET and self._path_is(req, b"/scan"):
            if self._state == ACTIVE:
                self._scan_request()
            page["kind"] = PAGE_TO_ROOT
        elif req.method == WEB_GET and any(self._path_is(req, p) for p in _ICONS):
            page["kind"] = PAGE_NOT_FOUND
        if self._trace is not None:
            self._trace("PROV web %d: %s %s host=%s -> %s" % (
                i, req.method_text.decode("utf-8", "replace"), req.path.decode("utf-8", "replace"),
                req.host.decode("utf-8", "replace") if req.has_host else "-",
                _PAGE_NAMES[page["kind"]]))
        slot["state"] = _SLOT_SEND
        slot["page"] = page
        slot["data"] = None
        slot["sent"] = 0
        slot["t0"] = now

    def _slot_end(self, i, now):
        slot = self._slots[i]
        self._slots[i] = None
        if self._req_slot == i:
            self._req_slot = -1  # the one request buffer, given back
        try:
            self._poller.unregister(slot["sock"])
        except (KeyError, ValueError, OSError):
            pass
        slot["sock"].close()
        if i == self._final_slot:
            self._final_ending = True
            self._final_end_t = now

    def _slot_read(self, i, now):
        """A waiting slot takes the one request buffer with its first byte (400 after 10 s of
        nothing); a reading one is routed when complete, or 400 after 5 s from its first byte."""
        slot = self._slots[i]
        if slot["state"] == _SLOT_WAIT:
            self._req = WebRequest()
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
            if slot["state"] == _SLOT_WAIT:
                slot["state"] = _SLOT_READ
                slot["t0"] = now
                self._req_slot = i
                self._req_next = (i + 1) % _SLOTS
            outcome, _ = self._req.feed(data)
        if slot["state"] == _SLOT_WAIT:
            if self._since(now, slot["t0"]) >= _IDLE_CONN_MS:
                # Closed unanswered: a browser's spare connection, used later, would read one
                if self._trace is not None:
                    self._trace("PROV web %d: idle, closed" % i)
                self._slot_end(i, now)
        elif outcome != REQ_MORE or self._since(now, slot["t0"]) >= _REQUEST_MS:
            self._route(i, REQ_DONE if outcome == REQ_DONE else REQ_BAD, now)

    def _slot_after(self, i, now):
        """After a read: a marked write run, the response built, the buffer given back."""
        slot = self._slots[i]
        if slot is not None and slot["state"] == _SLOT_SEND:
            self._act(slot, now)
            if slot["data"] is None:
                slot["data"] = web_response(**slot["page"])
        if self._req_slot == i and (slot is None or slot["state"] != _SLOT_READ):
            self._req_slot = -1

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
        """(1) new connections wait; (2) the one buffer's holder reads; (3) while it is free the
        waiting slots are offered it in turn, each once; (4) responses go out."""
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
                    "sock": conn, "state": _SLOT_WAIT, "t0": now, "data": None, "sent": 0,
                    "page": None, "act": 0, "act_i": 0, "act_seq": 0}
        if self._req_slot >= 0:
            h = self._req_slot
            self._slot_read(h, now)
            self._slot_after(h, now)
        first = self._req_next  # the turns' order, fixed for this poll
        for k in range(_SLOTS):
            if not self._net_open:
                return
            i = (first + k) % _SLOTS
            slot = self._slots[i]
            if slot is not None and slot["state"] == _SLOT_WAIT and self._req_slot < 0:
                self._slot_read(i, now)
                self._slot_after(i, now)
        for i in range(_SLOTS):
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
            if net in (_NET_BUSY, _NET_WAIT):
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
            if self._state == ACTIVE and self._scan_on:
                if not self._scan_waiting:
                    self._scan_waiting = True  # another 0x04 meanwhile shares the reply
                    self._scan_wait_t0 = now
                    self._scan_request()
            elif self._state in (STOPPING, LINGER):
                self._out_add(_OUT_SCAN, IMPROV_CMD_SCAN, reply)  # the list as it is
            else:
                self._out_add(_OUT_SCAN_END, IMPROV_CMD_SCAN, reply)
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
        if kind == _OUT_SCAN and entry[3] < len(self._nets):
            n = self._nets[entry[3]]  # a password needed: "YES"
            return improv_result(IMPROV_CMD_SCAN, (n[0], improv_rssi(n[1]),
                                                   "NO" if n[2] else "YES"))
        return improv_result(IMPROV_CMD_SCAN, ())

    def _pop(self, whole_reply):
        first = self._out[0]
        if not whole_reply and first[0] == _OUT_SCAN and first[3] < len(self._nets):
            first[3] += 1  # the list's next entry, one a poll
            self._tail = b""
            return
        reply = first[2]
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
        if self._scan_waiting and self._since(now, self._scan_wait_t0) >= _SCAN_MS:
            self._scan_answer()  # the list as it is, the scan still asked for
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


def _scan_keep(keep, e):
    """The C's owlink_scan_keep(): one entry per BSSID (e[1]), the stronger reading (e[3])
    kept; a new one appended while there is room, else in the weakest's place if stronger."""
    weakest = 0
    for i, k in enumerate(keep):
        if k[1] == e[1]:
            if e[3] > k[3]:
                keep[i] = e
            return
        if k[3] < keep[weakest][3]:
            weakest = i
    if len(keep) < _SCAN_KEEP:
        keep.append(e)
    elif e[3] > keep[weakest][3]:
        keep[weakest] = e


def _scan_add(nets, n):
    """The C's prov_scan_add(): a new SSID; when full, in the weakest's place if stronger."""
    if len(nets) < _SCAN_MAX:
        nets.append(n)
        return
    k = 0
    for j in range(1, len(nets)):
        if nets[j][1] < nets[k][1]:
            k = j
    if n[1] > nets[k][1]:
        nets[k] = n


def _scan_sort(nets):
    """The C's prov_scan_sort(): strongest first, an insertion sort (ties keep their order;
    MicroPython's list.sort isn't stable)."""
    for i in range(1, len(nets)):
        n = nets[i]
        j = i
        while j > 0 and nets[j - 1][1] < n[1]:
            nets[j] = nets[j - 1]
            j -= 1
        nets[j] = n


def _scan_list(results, drop_hidden):
    """scan() tuples (ssid, bssid, channel, rssi, security, ...) into the page's list of
    (ssid, rssi, open, channel): the C ports' buffer, then the handler's copy (each SSID once
    at its strongest, no hidden or non-UTF-8 one, at most 16, strongest first)."""
    keep = []
    for r in results:
        ssid = bytes(r[0])
        z = ssid.find(b"\0")
        if z >= 0:
            ssid = ssid[:z]  # as the C copies it into a C string
        if drop_hidden and not ssid:
            continue  # the C ESP32 ports scan without hidden networks
        _scan_keep(keep, (ssid, bytes(r[1]), r[2], r[3], r[4]))
    nets = []
    for ssid, _, channel, rssi, security in keep:
        if not ssid or not owlink._utf8_ok(ssid):
            continue
        name = ssid.decode()
        for n in nets:
            if n[0] == name:
                if rssi > n[1]:
                    n[1], n[2], n[3] = rssi, security == 0, channel
                break
        else:
            _scan_add(nets, [name, rssi, security == 0, channel])
    _scan_sort(nets)
    return [tuple(n) for n in nets]


def _value_of(pairs, key):
    for k, v in pairs or ():
        if k == key:
            return v
    return None


def _utf8_len(text, limit):
    """text's UTF-8 length, or limit + 1 when it isn't a str (or can't be UTF-8)."""
    if not isinstance(text, str):
        return limit + 1
    try:
        return len(text.encode())
    except UnicodeError:
        return limit + 1


def _check_page(fields, page_title, accent, accent_dark, logo_svg, strings):
    """The C's checks of the page's fields, texts and looks (ValueError): the fields as dicts
    with every key."""
    out = []
    for f in fields or ():
        if not isinstance(f, dict) or "key" not in f:
            raise ValueError("a field is a dict with a key")
        d = {"key": f["key"], "label": f.get("label"), "type": f.get("type", FIELD_TEXT),
             "max_len": f.get("max_len", _VALUE_MAX), "required": bool(f.get("required")),
             "placeholder": f.get("placeholder")}
        key = d["key"]
        if (not isinstance(key, str) or not 1 <= len(key) <= 15 or
                any(c not in _KEY_CHARS for c in key)):
            raise ValueError("a field's key: 1 to 15 bytes of a-z, 0-9 and _")
        if (d["type"] not in (FIELD_TEXT, FIELD_PASSWORD, FIELD_NUMBER, FIELD_CHECKBOX) or
                type(d["max_len"]) is not int or not 1 <= d["max_len"] <= _VALUE_MAX or
                (d["required"] and d["type"] == FIELD_CHECKBOX)):
            raise ValueError("a field's type, max_len (1 to 63), or required on a checkbox")
        for name in ("label", "placeholder"):
            if d[name] is not None and _utf8_len(d[name], 48) > 48:
                raise ValueError("a field's label and placeholder: at most 48 bytes")
        if any(o["key"] == key for o in out):
            raise ValueError("a field's key twice")
        out.append(d)
    if len(out) > FIELDS_MAX:
        raise ValueError("at most %d fields" % FIELDS_MAX)
    if page_title is not None and _utf8_len(page_title, 48) > 48:
        raise ValueError("page_title: at most 48 bytes")
    for colour in (accent, accent_dark):
        if colour is not None and (not isinstance(colour, str) or not 1 <= len(colour) <= 24 or
                                   any(c not in _CSS_CHARS for c in colour)):
            raise ValueError("an accent: 1 to 24 bytes of #, letters, digits, ( ) , . % and space")
    if logo_svg is not None:
        n = _utf8_len(logo_svg, 2048)
        if (not 5 <= n <= 2048 or not logo_svg.startswith("<svg") or
                not logo_svg.endswith("</svg>") or "<script" in logo_svg.lower()):
            raise ValueError("logo_svg: 5 to 2048 bytes from <svg to </svg>, without <script")
    for name, text in (strings or {}).items():
        if name not in TEXT_NAMES:
            raise ValueError("not a text's name: %r" % (name,))
        if text is not None and _utf8_len(text, 256) > 256:
            raise ValueError("a text: at most 256 bytes")
    return out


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
