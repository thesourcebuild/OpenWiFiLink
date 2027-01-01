"""An Improv Wi-Fi client over a serial port, for any board running OpenWiFiLink's handler (or
another Improv device): ask its state, its device info and the networks it sees, and give it a
network. The board's own log lines are shown between the packets.

    python tools/owlink_improv.py COM17 state info scan
    python tools/owlink_improv.py /dev/ttyACM0 wifi=MyNetwork      # the password is asked for
    python tools/owlink_improv.py COM17 --credentials examples/pico/basic/wifi_credentials.h wifi:1

Steps: state, info, scan, wifi=SSID (the password from OWLINK_WIFI_PASSWORD, else asked for
without echo), wifi:0 / wifi:1 (WIFI_SSID / WIFI_SSID2 of --credentials), bad:0 / bad:1 (that
network with a wrong password), wait:SECONDS. --mask hides every SSID and BSSID in the output;
a password is never printed. --no-reset opens the port with DTR and RTS released, for ESP32
boards that wire them to EN and IO0. Needs pyserial (pip install pyserial).
"""
import argparse
import getpass
import os
import re
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("owlink_improv.py needs pyserial: pip install pyserial")

TYPE_STATE, TYPE_ERROR, TYPE_RPC, TYPE_RESULT = 1, 2, 3, 4
CMD_WIFI, CMD_STATE, CMD_INFO, CMD_SCAN = 1, 2, 3, 4
STATES = {2: "Ready", 3: "Provisioning", 4: "Provisioned"}
ERRORS = {0: "none", 1: "invalid packet", 2: "unknown command", 3: "unable to connect",
          0xFF: "busy / other"}


def packet(ptype, data):
    """An Improv packet with its checksum, then a newline (as the browser client sends)."""
    p = b"IMPROV" + bytes((1, ptype, len(data))) + data
    return p + bytes((sum(p) & 0xFF,)) + b"\n"


def rpc(cmd, data=b""):
    return packet(TYPE_RPC, bytes((cmd, len(data))) + data)


def wifi_data(ssid, password):
    s, p = ssid.encode(), password.encode()
    if len(s) > 32 or len(p) > 64:
        sys.exit("an SSID holds at most 32 bytes and a password 64")
    return bytes((len(s),)) + s + bytes((len(p),)) + p


def read_credentials(path):
    """(WIFI_SSID, WIFI_PASSWORD), (WIFI_SSID2, WIFI_PASSWORD2) from a wifi_credentials.h."""
    text = open(path, encoding="utf-8").read()
    v = dict(re.findall(r'#define\s+(WIFI_\w+)\s+"([^"]*)"', text))
    return [(v.get("WIFI_SSID", ""), v.get("WIFI_PASSWORD", "")),
            (v.get("WIFI_SSID2", ""), v.get("WIFI_PASSWORD2", ""))]


class Board:
    def __init__(self, port, baud, known, mask, no_reset=False):
        self.known = known        # [(ssid, password)]: labelled <netN> when masked
        self.mask_on = mask
        self.secrets = [p for _, p in known if p]
        self.buf = b""
        self.s = None
        deadline = time.time() + 15
        while self.s is None:
            try:
                if no_reset:
                    s = serial.Serial(None, baud, timeout=0.05)
                    s.port = port
                    s.dtr = False  # an ESP32 board's IO0 (boot) and EN (reset): both released
                    s.rts = False
                    s.open()
                    self.s = s
                else:
                    self.s = serial.Serial(port, baud, timeout=0.05)
            except serial.SerialException:
                if time.time() > deadline:
                    raise
                time.sleep(0.2)
        if not no_reset:
            self.s.dtr = True     # a Pico's USB stdio counts that as a connected monitor
        self.t0 = time.time()

    def clean(self, text):
        for secret in self.secrets:
            text = text.replace(secret, "<password>")
        if self.mask_on:
            for i, (ssid, _) in enumerate(self.known):
                if ssid:
                    text = text.replace(ssid, "<net%d>" % i)
            text = re.sub(r"([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}", "<bssid>", text)
            text = re.sub(r"(ssid=)(?!<net\d>)(\S+)", r"\1<other>", text)
        return text

    def show(self, text):
        print("[%6.2f] %s" % (time.time() - self.t0, self.clean(text)), flush=True)

    def label(self, ssid):
        if not self.mask_on:
            return ssid
        for i, (known, _) in enumerate(self.known):
            if known == ssid:
                return "<net%d>" % i
        return "<other>"

    def describe(self, ptype, data):
        if ptype == TYPE_STATE:
            return "state: %s" % STATES.get(data[0], data[0])
        if ptype == TYPE_ERROR:
            return "error 0x%02X (%s)" % (data[0], ERRORS.get(data[0], "?"))
        if ptype == TYPE_RESULT:
            strings = []
            at = 2
            while at < len(data):
                n = data[at]
                strings.append(data[at + 1:at + 1 + n].decode("utf-8", "replace"))
                at += 1 + n
            if data[0] == CMD_SCAN:
                if not strings:
                    return "scan: end"
                return "scan: %s, %s dBm, password %s" % (self.label(strings[0]), strings[1],
                                                         strings[2])
            if data[0] == CMD_INFO and len(strings) == 4:
                return "device: %s %s on %s, named %s" % tuple(strings)
            return "result for 0x%02X: %s" % (data[0], strings)
        return "packet type %d: %r" % (ptype, data)

    def pump(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            try:
                self.buf += self.s.read(512)
            except serial.SerialException:
                self.show("(the port went away)")
                return
            while True:
                i = self.buf.find(b"IMPROV")
                nl = self.buf.find(b"\n")
                if i >= 0 and (nl < 0 or i < nl) and len(self.buf) >= i + 9:
                    n = self.buf[i + 8]
                    if len(self.buf) < i + 10 + n:
                        break
                    f = self.buf[i:i + 10 + n]
                    head = self.buf[:i].strip()
                    if head:
                        self.show(head.decode("utf-8", "replace"))
                    bad = "" if (sum(f[:-1]) & 0xFF) == f[-1] else " (bad checksum)"
                    self.show("  << " + self.describe(f[7], f[9:9 + n]) + bad)
                    self.buf = self.buf[i + 10 + n:]
                elif nl >= 0:
                    line, self.buf = self.buf[:nl], self.buf[nl + 1:]
                    text = line.decode("utf-8", "replace").rstrip("\r")
                    if text:
                        self.show(text)
                else:
                    break

    def send(self, data, what):
        self.show("  >> " + what)
        self.s.write(data)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("port")
    ap.add_argument("steps", nargs="+")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--credentials", help="a wifi_credentials.h, for wifi:0 / wifi:1")
    ap.add_argument("--mask", action="store_true", help="hide every SSID and BSSID")
    ap.add_argument("--no-reset", action="store_true",
                    help="DTR and RTS released (ESP32 boards: no reset when the port opens)")
    args = ap.parse_args()
    known = read_credentials(args.credentials) if args.credentials else []
    board = Board(args.port, args.baud, known, args.mask, args.no_reset)
    board.pump(1.0)
    for step in args.steps:
        if step == "state":
            board.send(rpc(CMD_STATE), "current state")
            board.pump(1.5)
        elif step == "info":
            board.send(rpc(CMD_INFO), "device info")
            board.pump(1.5)
        elif step == "scan":
            board.send(rpc(CMD_SCAN), "scan")
            board.pump(12.0)
        elif step.startswith("wifi=") or re.match(r"(wifi|bad):\d$", step):
            if step.startswith("wifi="):
                ssid = step[5:]
                password = os.environ.get("OWLINK_WIFI_PASSWORD")
                if password is None:
                    password = getpass.getpass("password for %s (empty: open): " % ssid)
                if password:  # an open network's empty one would mask every gap in the text
                    board.secrets.append(password)
                note = ""
            else:
                k = int(step[-1])
                if k >= len(known) or not known[k][0]:
                    sys.exit("%s needs --credentials with that network" % step)
                ssid, password = known[k]
                note = ""
                if step.startswith("bad:"):
                    password, note = "wrong-password-0", " (a wrong password)"
            board.send(rpc(CMD_WIFI, wifi_data(ssid, password)),
                       "network %s%s" % (board.label(ssid), note))
            board.pump(32.0)
        elif step.startswith("wait:"):
            board.pump(float(step[5:]))
        else:
            sys.exit("unknown step: %s" % step)
    board.s.close()


if __name__ == "__main__":
    main()
