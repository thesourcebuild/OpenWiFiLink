"""OpenWiFiLink's store for MicroPython: the networks, the configuration and the application's
values in two slots, through a backend of four methods; the same record, bytes and slot rules
as the C owlink_store (docs/storage.md).

    store = owlink_store.Store(owlink_store.FileBackend(), load_default)
    d = store.data          # a record (store.loaded), or load_default()'s defaults
    store.save(networks, config)
    result, values = store.read_values()

A backend has init(), write(slot, data) and erase(slot), each returning True (False: the
storage failed), read(slot, offset, n) returning exactly n bytes (or False), and slot_size.
"""

import struct

import owlink

try:
    from binascii import crc32 as _binascii_crc32
except ImportError:  # a port without binascii.crc32: the bitwise loop below
    _binascii_crc32 = None

NETWORKS_MAX = 4      # the most networks a save or an edit writes and a load copies
RECORD_NETWORKS = 8   # the networks a record has room for
RECORD_SIZE = 1816
HOST_MAX = 253
PATH_MAX = 128
VALUES_MAX = 480
KEY_MAX = 15
VALUE_MAX = 63

EDIT_NONE = 0
EDIT_FIRST = 1   # put net first, the same SSID removed, one over the limit dropped
EDIT_MOVE = 2    # entry i to position j
EDIT_FORGET = 3  # remove entry i

_EIO = 5
_VERSION = 1
_MAGIC = b"OWLS"
_HEADER = "<4sHHII"   # magic, version, length, sequence, crc: 16 bytes
_NET = "33s65s6sB"    # ssid, password, bssid, flags: 105 bytes
# 1800 bytes: the configuration, 8 network entries, reserved, values_len, 2 reserved, values
_BODY = "<16Ih2H12B4s4sBB254s129s" + _NET * RECORD_NETWORKS + "BH2s480s"
_BODY_LEN = 1800
_CHUNK = 32
_FLAG_CONFIG = 0x01
_FLAG_HOST = 0x02
_FLAG_PATH = 0x04
_NET_PASSWORD = 0x01
_V_COUNT = 34   # indexes into the unpacked body
_V_NETS = 37
_V_VALUES_LEN = 70
_V_VALUES = 72

# The body's fields, grouped by width as the C owlink_store_body_t
_U32 = ("poll_period_ms", "start_timeout_ms", "join_timeout_ms", "recovery_timeout_ms",
        "backoff_base_ms", "backoff_max_ms", "leave_timeout_ms", "scan_timeout_ms",
        "health_period_ms", "health_timeout_ms", "cooldown_ms", "roam_check_ms",
        "roam_scan_ms", "roam_scan_min_ms", "inet_period_ms", "inet_timeout_ms")
_U16 = ("inet_port", "inet_status")
_U8 = ("jitter_pct", "restart_after_failures", "select", "prefer_last", "health_failures",
       "scan_bssid", "cooldown_failures", "roam_margin_db", "roam_scope", "inet_kind",
       "inet_failures", "inet_rejoin")
_BOOLS = ("prefer_last", "scan_bssid", "inet_rejoin")
_KEY_CHARS = b"abcdefghijklmnopqrstuvwxyz0123456789_"


def crc32(data, crc=0):
    """zlib's CRC-32 of data, continued from crc (0 to start)."""
    if _binascii_crc32 is not None:
        return _binascii_crc32(data, crc) & 0xFFFFFFFF
    c = crc ^ 0xFFFFFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0xEDB88320 if c & 1 else c >> 1
    return c ^ 0xFFFFFFFF


def _later(a, b):
    """True when sequence a is later than b (serial arithmetic)."""
    d = (a - b) & 0xFFFFFFFF
    return d != 0 and d < 0x80000000


def _next(sequence):
    """The sequence after this one: never 0, so 0 can mean "any"."""
    sequence = (sequence + 1) & 0xFFFFFFFF
    return sequence if sequence else 1


def _text(raw):
    """The str before the first NUL of raw, or None when there is no NUL or it isn't UTF-8."""
    end = raw.find(b"\x00")
    if end < 0:
        return None
    try:
        return raw[:end].decode()
    except UnicodeError:
        return None


def _is_int(value):
    return type(value) is int


def _key_ok(key):
    """A key's bytes: 1 to 15 of a-z, 0-9 and _ (the C owlink_store_key_ok())."""
    return 1 <= len(key) <= KEY_MAX and all(c in _KEY_CHARS for c in key)


def _value_ok(value):
    """A value's bytes: 0 to 63 of UTF-8, without NUL."""
    return len(value) <= VALUE_MAX and b"\x00" not in value and owlink._utf8_ok(value)


def _parse_values(area, length):
    """The values area's pairs as (key, value) str pairs, or None when it breaks the rules:
    pairs filling exactly length bytes, valid keys strictly increasing, valid values."""
    if length > VALUES_MAX:
        return None
    pairs = []
    prev = None
    at = 0
    while at < length:
        kn = area[at:length].find(b"\x00")
        if kn < 0:
            return None
        key = area[at:at + kn]
        vat = at + kn + 1
        vn = area[vat:length].find(b"\x00") if vat < length else -1
        if vn < 0:
            return None
        value = area[vat:vat + vn]
        if not _key_ok(key) or (prev is not None and not prev < key) or not _value_ok(value):
            return None
        pairs.append((key.decode(), value.decode()))
        prev = key
        at = vat + vn + 1
    return pairs


def _values_area(pairs):
    """(key, value) str pairs, sorted by key, as the area's bytes."""
    return b"".join(k.encode() + b"\x00" + v.encode() + b"\x00" for k, v in
                    sorted(pairs, key=lambda kv: kv[0].encode()))


def store_value(values, key):
    """key's value in a list of (key, value) pairs, or None when absent ("" is an empty
    value)."""
    for k, v in values or ():
        if k == key:
            return v
    return None


def _net_result(ssid, password, bssid):
    """The C owlink_networks_check()'s result for one network, by name ("OK" when valid)."""
    if not 1 <= len(ssid.encode()) <= 32 or "\x00" in ssid:
        return "ERR_SSID"
    if password is not None and (len(password.encode()) > 64 or "\x00" in password):
        return "ERR_PASSWORD"
    if bssid is not None and (len(bssid) != 6 or (any(bssid) and bssid[0] & 1)):
        return "ERR_BSSID"
    return "OK"


def _check_fields(cfg):
    """The checks the bytes need and OWLink doesn't make, whatever each feature: ValueError
    (the addresses and the keywords OWLink checks itself)."""
    for key in _U32:
        if not _is_int(cfg[key]) or not 0 <= cfg[key] <= 0xFFFFFFFF:
            raise ValueError(key + " is an int of 0 to 2^32 - 1")
    for key in _U16:
        if not _is_int(cfg[key]) or not 0 <= cfg[key] <= 0xFFFF:
            raise ValueError(key + " is an int of 0 to 65535")
    for key in _U8:
        value = cfg[key]
        if key in _BOOLS:
            if value is not True and value is not False and not (_is_int(value) and
                                                                 value in (0, 1)):
                raise ValueError(key + " is a bool")
        elif not _is_int(value) or not 0 <= value <= 255:
            raise ValueError(key + " is an int of 0 to 255")
    if not _is_int(cfg["roam_rssi_dbm"]) or not -32768 <= cfg["roam_rssi_dbm"] <= 32767:
        raise ValueError("roam_rssi_dbm is an int of -32768 to 32767")
    for key, limit in (("inet_host", HOST_MAX), ("inet_path", PATH_MAX)):
        value = cfg[key]
        if value is not None and (not isinstance(value, str) or "\x00" in value or
                                  len(value.encode()) > limit):
            raise ValueError(key + " is None or a str of at most %d bytes" % limit)


def _check_body(body):
    """The body's checks: (networks, config, values) with every network (all count entries, up
    to 8), or None when the record is invalid."""
    v = struct.unpack(_BODY, body)
    flags, count = v[33], v[_V_COUNT]
    if not 1 <= count <= RECORD_NETWORKS:
        return None
    networks = []
    for i in range(count):
        ssid_raw, password_raw, bssid, net_flags = v[_V_NETS + 4 * i:_V_NETS + 4 + 4 * i]
        ssid = _text(ssid_raw)
        password = _text(password_raw) if net_flags & _NET_PASSWORD else None
        if ssid is None or (net_flags & _NET_PASSWORD and password is None):
            return None
        networks.append((ssid, password, bssid if any(bssid) else None))
    try:
        owlink.check_networks(networks)
    except ValueError:
        return None
    config = {}
    if flags & _FLAG_CONFIG:
        for i, key in enumerate(_U32):
            config[key] = v[i]
        config["roam_rssi_dbm"] = v[16]
        config["inet_port"], config["inet_status"] = v[17], v[18]
        for i, key in enumerate(_U8):
            config[key] = v[19 + i]
        for key in _BOOLS:
            if config[key] > 1:
                return None
            config[key] = config[key] == 1
        config["health_target"] = tuple(v[31])
        config["inet_dns_server"] = tuple(v[32])
        config["inet_host"] = _text(v[35]) if flags & _FLAG_HOST else None
        config["inet_path"] = _text(v[36]) if flags & _FLAG_PATH else None
        if ((flags & _FLAG_HOST and config["inet_host"] is None) or
                (flags & _FLAG_PATH and config["inet_path"] is None)):
            return None
        try:
            owlink.check_config(**config)
        except ValueError:
            return None
    values = _parse_values(v[_V_VALUES], v[_V_VALUES_LEN])
    if values is None:
        return None
    return networks, config, values


class StoreData:
    """What open loaded: networks as (ssid, password, bssid or None), at most NETWORKS_MAX,
    config as all 35 OWLink keywords ({} when none was saved), and the record's sequence."""

    def __init__(self, networks, config, sequence):
        self.networks = networks
        self.config = config
        self.sequence = sequence


class Store:
    """Opens and loads at construction. store.data is the record loaded (store.loaded True), or
    with nothing valid stored the defaults load_default() returns as (networks, config),
    checked as save() checks them and never saved (store.loaded False, sequence 0); None
    without load_default. An exception from load_default() or its checks passes through."""

    def __init__(self, backend, load_default=None):
        for name in ("init", "read", "write", "erase"):
            if not callable(getattr(backend, name, None)):
                raise ValueError("the backend has no " + name + "()")
        slot_size = getattr(backend, "slot_size", 0)
        if not _is_int(slot_size) or slot_size < RECORD_SIZE:
            raise ValueError("the backend's slot_size is below %d" % RECORD_SIZE)
        self._backend = backend
        self._slot_size = slot_size
        self._opened = False
        self.current = -1   # the slot holding the loaded or saved record
        self.highest = 0    # the highest sequence seen; a save writes one past it
        self.data = None
        self.loaded = False  # store.data came from storage (the C OWLINK_OK)
        if backend.init() is not True:
            raise OSError(_EIO)
        self.data = self._scan()[0]
        self._opened = True
        if self.data is not None:
            self.loaded = True
        elif load_default is not None:
            networks, config = load_default()
            entries, cfg = self._checked(networks, config)
            # As a save and a load would give it, from the same bytes: nothing aliased
            body = self._record(entries, cfg, 0, b"")[16:]
            found = _check_body(body)
            self.data = StoreData(found[0][:NETWORKS_MAX], found[1], 0)

    def _read(self, slot, offset, n):
        data = self._backend.read(slot, offset, n)
        if not isinstance(data, (bytes, bytearray)) or len(data) != n:
            raise OSError(_EIO)
        return bytes(data)

    def _read_slot(self, slot):
        """(header, body, valid): the header, the body's first 1800 bytes when intact, and
        whether the CRC (over its whole length) passes."""
        header = self._read(slot, 0, 16)
        magic, version, length, _, crc = struct.unpack(_HEADER, header)
        if (magic != _MAGIC or version != _VERSION or length < _BODY_LEN or
                length > self._slot_size - 16):
            return header, None, False
        body = self._read(slot, 16, _BODY_LEN)
        c = crc32(body, crc32(header[:12]))
        at = _BODY_LEN
        while at < length:
            n = min(_CHUNK, length - at)
            c = crc32(self._read(slot, 16 + at, n), c)
            at += n
        return header, body, c == crc

    def _scan(self):
        """Both slots read, the current slot set: (StoreData or None, body or None, values or
        None) of the newest valid record. The highest sequence is set from scratch at open and
        never lowered once open. OSError when a read fails (current and highest undefined)."""
        before, keep = self.highest, self._opened
        self.current = -1
        self.highest = 0
        seen = [None, None]
        valid = [False, False]
        have = False
        for slot in (0, 1):
            header, _, ok = self._read_slot(slot)
            seen[slot] = header
            valid[slot] = ok
            if ok:
                sequence = struct.unpack_from("<I", header, 8)[0]
                if not have or _later(sequence, self.highest):
                    self.highest = sequence
                have = True
        if keep and (not have or _later(before, self.highest)):
            self.highest = before  # so a sequence never repeats within a boot
        later1 = valid[1] and (not valid[0] or _later(struct.unpack_from("<I", seen[1], 8)[0],
                                                      struct.unpack_from("<I", seen[0], 8)[0]))
        for slot in ((1, 0) if later1 else (0, 1)):
            if not valid[slot]:
                continue
            header, body, ok = self._read_slot(slot)
            if ok and header == seen[slot]:
                found = _check_body(body)
                if found is not None:
                    self.current = slot
                    sequence = struct.unpack_from("<I", header, 8)[0]
                    return StoreData(found[0][:NETWORKS_MAX], found[1], sequence), body, found
        return None, None, None

    def _load_current(self):
        """The current record read whole and checked; if that fails, both slots scanned again
        (as reload) and the new current one used: ("OK", body, found), ("ERR_NO_ENTRY", None,
        None) or ("ERR_STORAGE", None, None) (the store as it was); found holds the sequence
        last."""
        if self.current < 0:
            return "ERR_NO_ENTRY", None, None
        try:
            header, body, ok = self._read_slot(self.current)
            found = _check_body(body) if ok else None
        except OSError:
            found = None
        if found is not None:
            return "OK", body, found + (struct.unpack_from("<I", header, 8)[0],)
        current, highest = self.current, self.highest
        try:
            data, body, found = self._scan()
        except OSError:
            self.current, self.highest = current, highest
            return "ERR_STORAGE", None, None
        if found is None:
            return "ERR_NO_ENTRY", None, None
        return "OK", body, found + (data.sequence,)

    def reload(self):
        """Read the slots again, as at construction but without init() or load_default: the
        newest valid record (a StoreData), or None when nothing valid is stored. store.data
        doesn't change. OSError when the storage fails: the store then stays as it was."""
        current, highest = self.current, self.highest
        try:
            return self._scan()[0]
        except OSError:
            self.current, self.highest = current, highest
            raise

    def _record(self, entries, cfg, sequence, values):
        if cfg is None:
            cfg = owlink._CONFIG_DEFAULTS
            flags = 0
        else:
            flags = _FLAG_CONFIG
            if cfg["inet_host"] is not None:
                flags |= _FLAG_HOST
            if cfg["inet_path"] is not None:
                flags |= _FLAG_PATH
        fields = [cfg[key] for key in _U32]
        fields += [cfg["roam_rssi_dbm"], cfg["inet_port"], cfg["inet_status"]]
        fields += [int(cfg[key]) for key in _U8]
        fields += [bytes(cfg["health_target"]), bytes(cfg["inet_dns_server"])]
        fields += [flags, len(entries)]
        fields += [(cfg["inet_host"] or "").encode() if flags else b"",
                   (cfg["inet_path"] or "").encode() if flags else b""]
        for i in range(RECORD_NETWORKS):
            if i < len(entries):
                ssid, password, bssid = entries[i]
                fields += [ssid.encode(), (password or "").encode(), bssid or bytes(6),
                           _NET_PASSWORD if password is not None else 0]
            else:
                fields += [b"", b"", bytes(6), 0]
        fields += [0, len(values), b"", values]  # reserved, values_len, reserved2, values
        body = struct.pack(_BODY, *fields)
        header = struct.pack("<4sHHI", _MAGIC, _VERSION, _BODY_LEN, sequence)
        return header + struct.pack("<I", crc32(body, crc32(header))) + body

    def _verify(self, slot, record):
        for at in range(0, RECORD_SIZE, _CHUNK):
            n = min(_CHUNK, RECORD_SIZE - at)
            if self._read(slot, at, n) != record[at:at + n]:
                return False
        return True

    def _commit(self, entries, cfg, values):
        """Write the record to the slot that isn't current and read it back: the sequence
        written, or the OSError (that slot erased, current and highest as they were)."""
        sequence = _next(self.highest)
        target = 1 if self.current == 0 else 0
        record = self._record(entries, cfg, sequence, values)
        failure = None
        try:
            if not (self._backend.erase(target) is True and
                    self._backend.write(target, record) is True and
                    self._verify(target, record)):
                failure = OSError(_EIO)
        except OSError as e:
            failure = e
        if failure is not None:
            try:  # so a record written whole doesn't outrank the current one at the next open
                self._backend.erase(target)
            except Exception:
                pass
            return failure
        self.current = target
        self.highest = sequence
        return sequence

    def _checked(self, networks, config):
        """save()'s checks, in its order: (entries, the full config or None)."""
        try:
            count = len(networks)
        except TypeError:
            raise ValueError("networks must be a list of (ssid, password) pairs")
        if not 1 <= count <= NETWORKS_MAX:
            raise ValueError("a list of 1 to %d networks" % NETWORKS_MAX)
        entries = owlink.check_networks(networks)
        cfg = None
        if config:
            cfg = dict(owlink._CONFIG_DEFAULTS)
            cfg.update(config)
            _check_fields(cfg)
            owlink.check_config(**cfg)  # TypeError for an unknown keyword
        return entries, cfg

    def save(self, networks, config=None):
        """Save 1 to NETWORKS_MAX networks and config (None or {}: no configuration) into the
        slot that isn't current, read back; the current record's values are kept. ValueError or
        TypeError for bad arguments; OSError when the storage fails (the current record is
        untouched)."""
        entries, cfg = self._checked(networks, config)
        result, body, found = self._load_current()
        if result == "ERR_STORAGE":
            raise OSError(_EIO)
        values = _values_area(found[2]) if result == "OK" else b""
        written = self._commit(entries, cfg, values)
        if isinstance(written, OSError):
            raise written

    def read_values(self):
        """The current record's values: ("OK", a list of (key, value) str pairs sorted by key),
        ("ERR_NO_ENTRY", None) or ("ERR_STORAGE", None)."""
        result, _, found = self._load_current()
        return result, (found[2] if result == "OK" else None)

    def edit(self, sequence=0, op=EDIT_NONE, i=0, j=0, net=None, bssid=None, set_values=(),
             keep=(), make_room=False):
        """Apply an edit to the current record and save it as save() does (the C
        owlink_store_edit()): (result name, StoreData or None, values or None), the data and
        values only for "OK". net is (ssid, password); set_values (key, value) pairs, value
        None removing the key; keep keys make_room never removes. TypeError only for an
        argument of the wrong type."""
        for name, value in (("sequence", sequence), ("op", op), ("i", i), ("j", j)):
            if not _is_int(value):
                raise TypeError(name + " must be an int")
        if net is not None and (not isinstance(net, (tuple, list)) or len(net) != 2 or
                                not isinstance(net[0], str) or
                                not (net[1] is None or isinstance(net[1], str))):
            raise TypeError("net must be (ssid, password)")
        if bssid is not None and not isinstance(bssid, (bytes, bytearray)):
            raise TypeError("bssid must be bytes")
        set_values = tuple(set_values)
        keep = tuple(keep)
        for entry in set_values:
            if (not isinstance(entry, (tuple, list)) or len(entry) != 2 or
                    not isinstance(entry[0], str) or
                    not (entry[1] is None or isinstance(entry[1], str))):
                raise TypeError("set_values holds (key, value) str pairs")
        for key in keep:
            if not isinstance(key, str):
                raise TypeError("keep holds str keys")
        fail = ("ERR_NULL", None, None)
        if op == EDIT_FIRST and net is None:
            return fail
        if not 0 <= op <= EDIT_FORGET or len(set_values) > 16 or len(keep) > 16:
            return "ERR_CONFIG", None, None
        pin = bytes(bssid) if bssid is not None else None
        if op == EDIT_FIRST:
            r = _net_result(net[0], net[1], pin)
            if r != "OK":
                return r, None, None
        for key, value in set_values:
            if not _key_ok(key.encode()) or (value is not None and not _value_ok(value.encode())):
                return "ERR_CONFIG", None, None
        for key in keep:
            if not _key_ok(key.encode()):
                return "ERR_CONFIG", None, None
        result, body, found = self._load_current()
        if result == "ERR_STORAGE":
            return "ERR_STORAGE", None, None
        if sequence != 0 and (result != "OK" or found[3] != sequence):
            return "ERR_STALE", None, None
        if result != "OK" and op != EDIT_FIRST:
            return "ERR_NO_ENTRY", None, None
        if result == "OK":
            nets, cfg, values = list(found[0][:NETWORKS_MAX]), found[1] or None, found[2]
            if cfg is not None:
                full = dict(owlink._CONFIG_DEFAULTS)
                full.update(cfg)
                cfg = full
        else:
            nets, cfg, values = [], None, []
        # The network step
        if op == EDIT_FIRST:
            same = [k for k, n in enumerate(nets) if n[0] == net[0]]
            if same:
                del nets[same[0]]
            elif len(nets) == NETWORKS_MAX:
                del nets[-1]  # full: the last one goes
            nets.insert(0, (net[0], net[1], pin if pin is not None and any(pin) else None))
        elif op == EDIT_MOVE:
            if not (0 <= i < len(nets) and 0 <= j < len(nets)):
                return "ERR_CONFIG", None, None
            nets.insert(j, nets.pop(i))
        elif op == EDIT_FORGET:
            if not 0 <= i < len(nets):
                return "ERR_CONFIG", None, None
            if len(nets) == 1:
                return "ERR_NETWORKS", None, None
            del nets[i]
        # The values, in order; make_room removes the last unnamed key first
        named = set(k for k, _ in set_values) | set(keep)
        pairs = list(values)
        for key, value in set_values:
            pairs = [p for p in pairs if p[0] != key]
            if value is None:
                continue
            need = len(key.encode()) + len(value.encode()) + 2

            def used():
                return sum(len(k.encode()) + len(v.encode()) + 2 for k, v in pairs)
            while used() + need > VALUES_MAX and make_room:
                unnamed = [p for p in pairs if p[0] not in named]
                if not unnamed:
                    break
                last = sorted(unnamed, key=lambda kv: kv[0].encode())[-1]
                pairs.remove(last)
            if used() + need > VALUES_MAX:
                return "ERR_CONFIG", None, None
            pairs.append((key, value))
        pairs = sorted(pairs, key=lambda kv: kv[0].encode())
        written = self._commit(nets, cfg, _values_area(pairs))
        if isinstance(written, OSError):
            return "ERR_STORAGE", None, None
        data = StoreData(nets[:NETWORKS_MAX], dict(cfg) if cfg is not None else {}, written)
        return "OK", data, pairs

    def erase(self):
        """Erase both slots, the current one last. OSError when the storage fails."""
        second = 0 if self.current == 0 else 1
        if self._backend.erase(1 - second) is not True:
            raise OSError(_EIO)
        self.current = -1
        if self._backend.erase(second) is not True:
            raise OSError(_EIO)


class FileBackend:
    """Two files, prefix + ".0" and prefix + ".1", on the board's file system."""

    slot_size = 2048

    def __init__(self, prefix="owlink"):
        self._prefix = prefix

    def _name(self, slot):
        return "%s.%d" % (self._prefix, slot)

    def init(self):
        return True

    def read(self, slot, offset, n):
        try:
            with open(self._name(slot), "rb") as f:
                f.seek(offset)
                data = f.read(n)
        except OSError as e:
            if e.args and e.args[0] == 2:  # ENOENT: a missing file reads as erased
                data = b""
            else:
                raise
        return data + b"\xff" * (n - len(data))

    def write(self, slot, data):
        with open(self._name(slot), "wb") as f:
            f.write(data)
        return True

    def erase(self, slot):
        import os
        try:
            os.remove(self._name(slot))
        except OSError as e:
            if not (e.args and e.args[0] == 2):  # a missing file is already erased
                raise
        return True
