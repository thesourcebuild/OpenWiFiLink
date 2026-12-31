"""OpenWiFiLink's store for MicroPython: up to 8 networks and the configuration in two slots,
through a backend of four methods; the same record, bytes and slot rules as the C
owlink_store (docs/storage.md).

    store = owlink_store.Store(owlink_store.FileBackend(), load_default)
    d = store.data          # a record (store.loaded), or load_default()'s defaults
    store.save(networks, config)

A backend has init(), write(slot, data) and erase(slot), each returning True (False: the
storage failed), read(slot, offset, n) returning exactly n bytes (or False), and slot_size.
"""

import struct

import owlink

try:
    from binascii import crc32 as _binascii_crc32
except ImportError:  # a port without binascii.crc32: the bitwise loop below
    _binascii_crc32 = None

NETWORKS_MAX = 8
RECORD_SIZE = 1332
HOST_MAX = 253
PATH_MAX = 128

_EIO = 5
_VERSION = 1
_MAGIC = b"OWLS"
_HEADER = "<4sHHII"   # magic, version, length, sequence, crc: 16 bytes
_NET = "33s65s6sB"    # ssid, password, bssid, flags: 105 bytes
_BODY = "<16Ih2H12B4s4sBB254s129s" + _NET * NETWORKS_MAX + "B"  # 1316 bytes, reserved last
_BODY_V1 = 1316
_CHUNK = 32
_FLAG_CONFIG = 0x01
_FLAG_HOST = 0x02
_FLAG_PATH = 0x04
_NET_PASSWORD = 0x01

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


class StoreData:
    """What open loaded: networks as (ssid, password, bssid or None), config as all 35 OWLink
    keywords ({} when none was saved), and the record's sequence."""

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
        self.current = -1   # the slot holding the loaded or saved record
        self.highest = 0    # the highest sequence seen; a save writes one past it
        self.data = None
        self.loaded = False  # store.data came from storage (the C OWLINK_OK)
        if backend.init() is not True:
            raise OSError(_EIO)
        self._open()
        if self.data is not None:
            self.loaded = True
        elif load_default is not None:
            networks, config = load_default()
            entries, cfg = self._checked(networks, config)
            # As a save and a load would give it, from the same bytes: nothing aliased
            self.data = self._load_body(self._record(entries, cfg, 0)[16:], 0)

    def _read(self, slot, offset, n):
        data = self._backend.read(slot, offset, n)
        if not isinstance(data, (bytes, bytearray)) or len(data) != n:
            raise OSError(_EIO)
        return bytes(data)

    def _read_slot(self, slot):
        """(header, body, valid): the header, the body's first 1316 bytes when intact, and
        whether the CRC (over its whole length) passes."""
        header = self._read(slot, 0, 16)
        magic, version, length, _, crc = struct.unpack(_HEADER, header)
        if (magic != _MAGIC or version != _VERSION or length < _BODY_V1 or
                length > self._slot_size - 16):
            return header, None, False
        body = self._read(slot, 16, _BODY_V1)
        c = crc32(body, crc32(header[:12]))
        at = _BODY_V1
        while at < length:
            n = min(_CHUNK, length - at)
            c = crc32(self._read(slot, 16 + at, n), c)
            at += n
        return header, body, c == crc

    def _load_body(self, body, sequence):
        """The body's checks, then StoreData; None when the slot is invalid."""
        v = struct.unpack(_BODY, body)
        flags, count = v[33], v[34]
        if not 1 <= count <= NETWORKS_MAX:
            return None
        networks = []
        for i in range(count):
            ssid_raw, password_raw, bssid, net_flags = v[37 + 4 * i:41 + 4 * i]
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
        return StoreData(networks, config, sequence)

    def _open(self):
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
        later1 = valid[1] and (not valid[0] or _later(struct.unpack_from("<I", seen[1], 8)[0],
                                                      struct.unpack_from("<I", seen[0], 8)[0]))
        for slot in ((1, 0) if later1 else (0, 1)):
            if not valid[slot]:
                continue
            header, body, ok = self._read_slot(slot)
            if ok and header == seen[slot]:
                data = self._load_body(body, struct.unpack_from("<I", header, 8)[0])
                if data is not None:
                    self.data = data
                    self.current = slot
                    return

    def reload(self):
        """Read the slots again, as at construction but without init() or load_default: the
        newest valid record (a StoreData), or None when nothing valid is stored. store.data
        doesn't change. OSError when the storage fails: the store then stays as it was."""
        current, highest, data = self.current, self.highest, self.data
        self.current = -1
        self.highest = 0
        self.data = None
        try:
            self._open()
        except OSError:
            self.current, self.highest = current, highest
            raise
        finally:
            loaded, self.data = self.data, data
        return loaded

    def _record(self, entries, cfg, sequence):
        if cfg is None:
            cfg = owlink._CONFIG_DEFAULTS
            flags = 0
        else:
            flags = _FLAG_CONFIG
            if cfg["inet_host"] is not None:
                flags |= _FLAG_HOST
            if cfg["inet_path"] is not None:
                flags |= _FLAG_PATH
        values = [cfg[key] for key in _U32]
        values += [cfg["roam_rssi_dbm"], cfg["inet_port"], cfg["inet_status"]]
        values += [int(cfg[key]) for key in _U8]
        values += [bytes(cfg["health_target"]), bytes(cfg["inet_dns_server"])]
        values += [flags, len(entries)]
        values += [(cfg["inet_host"] or "").encode() if flags else b"",
                   (cfg["inet_path"] or "").encode() if flags else b""]
        for i in range(NETWORKS_MAX):
            if i < len(entries):
                ssid, password, bssid = entries[i]
                values += [ssid.encode(), (password or "").encode(), bssid or bytes(6),
                           _NET_PASSWORD if password is not None else 0]
            else:
                values += [b"", b"", bytes(6), 0]
        values.append(0)  # reserved
        body = struct.pack(_BODY, *values)
        header = struct.pack("<4sHHI", _MAGIC, _VERSION, _BODY_V1, sequence)
        return header + struct.pack("<I", crc32(body, crc32(header))) + body

    def _verify(self, slot, record):
        for at in range(0, RECORD_SIZE, _CHUNK):
            n = min(_CHUNK, RECORD_SIZE - at)
            if self._read(slot, at, n) != record[at:at + n]:
                return False
        return True

    def _checked(self, networks, config):
        """save()'s checks, in its order: (entries, the full config or None)."""
        try:
            count = len(networks)
        except TypeError:
            raise ValueError("networks must be a list of (ssid, password) pairs")
        if not 1 <= count <= NETWORKS_MAX:
            raise ValueError("a list of 1 to 8 networks")
        entries = owlink.check_networks(networks)
        cfg = None
        if config:
            cfg = dict(owlink._CONFIG_DEFAULTS)
            cfg.update(config)
            _check_fields(cfg)
            owlink.check_config(**cfg)  # TypeError for an unknown keyword
        return entries, cfg

    def save(self, networks, config=None):
        """Save 1 to 8 networks and config (None or {}: no configuration) into the slot that
        isn't current, read back. ValueError or TypeError for bad arguments; OSError when the
        storage fails (the current record is untouched)."""
        entries, cfg = self._checked(networks, config)
        sequence = (self.highest + 1) & 0xFFFFFFFF
        target = 1 if self.current == 0 else 0
        record = self._record(entries, cfg, sequence)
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
            raise failure
        self.current = target
        self.highest = sequence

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
