#!/usr/bin/env python3
"""Set a Barometric Buddy's Wi-Fi over USB (Improv Wi-Fi serial), without a browser.

    python tools/improv.py COM6                      # show device info and Wi-Fi state
    python tools/improv.py COM6 --scan               # list the networks it can see
    python tools/improv.py COM6 --ssid "Home"        # asks for the password, then joins and saves it
    python tools/improv.py COM6 --ssid "Home" --password "..."

The unit tries the network first and saves it only once it has joined. Needs pyserial
(PlatformIO's Python has it: ~/.platformio/penv/Scripts/python tools/improv.py ...).
"""
import argparse
import getpass
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial is missing: pip install pyserial (or use PlatformIO's python)")

HEADER = b"IMPROV"
VERSION = 1
T_STATE, T_ERROR, T_RPC, T_RESULT = 1, 2, 3, 4
C_WIFI, C_STATE, C_INFO, C_SCAN = 1, 2, 3, 4
STATES = {0: "stopped", 1: "awaiting authorization", 2: "ready (no Wi-Fi saved, or not connected)",
          3: "connecting", 4: "connected"}
ERRORS = {0: "no error", 1: "invalid packet", 2: "unknown command", 3: "unable to connect",
          0xFF: "unknown error"}


def frame(ptype, data):
    f = HEADER + bytes([VERSION, ptype, len(data)]) + bytes(data)
    return f + bytes([sum(f) & 0xFF])


def rpc(cmd, payload=b""):
    return frame(T_RPC, bytes([cmd, len(payload)]) + payload)


def strings(data):
    """RPC result data: cmd, length, length-prefixed strings."""
    out, i, end = [], 2, 2 + data[1]
    while i < end and i < len(data):
        n = data[i]
        out.append(data[i + 1:i + 1 + n].decode("utf-8", "replace"))
        i += 1 + n
    return data[0], out


class Port:
    def __init__(self, name):
        self.s = serial.Serial()
        self.s.port = name
        self.s.baudrate = 115200
        self.s.timeout = 0.1
        self.s.dtr = False  # don't reset the board through the auto-reset circuit
        self.s.rts = False
        self.s.open()
        self.buf = b""

    def send(self, data):
        self.s.write(data)

    def packets(self, timeout):
        """Yield (type, data) for each valid frame until timeout; log lines pass to stderr."""
        end = time.time() + timeout
        while time.time() < end:
            self.buf += self.s.read(256)
            while True:
                i = self.buf.find(HEADER)
                if i < 0:
                    self._log(self.buf[:-5] if len(self.buf) > 5 else b"")
                    self.buf = self.buf[-5:] if len(self.buf) > 5 else self.buf
                    break
                self._log(self.buf[:i])
                self.buf = self.buf[i:]
                if len(self.buf) < 9:
                    break
                n = self.buf[8]
                if len(self.buf) < 10 + n:
                    break
                f, self.buf = self.buf[:10 + n], self.buf[10 + n:]
                if f[6] == VERSION and sum(f[:-1]) & 0xFF == f[-1]:
                    yield f[7], f[9:9 + n]

    def _log(self, b):
        if b and VERBOSE:
            sys.stderr.write(b.decode("utf-8", "replace"))


def ask(port, cmd, payload=b"", timeout=3, tries=5):
    """Send an RPC and collect what comes back (states, errors, results)."""
    for _ in range(tries):
        port.send(rpc(cmd, payload))
        got = []
        for p in port.packets(timeout):
            got.append(p)
            if p[0] == T_ERROR or (p[0] == T_RESULT and cmd != C_SCAN) or \
                    (p[0] == T_STATE and cmd == C_STATE and p[1][0] != 4):
                return got
            if cmd == C_SCAN and p[0] == T_RESULT and p[1][1] == 0:
                return got
        if got:
            return got
    return []


def show_state(packets):
    for t, d in packets:
        if t == T_STATE:
            print("Wi-Fi:", STATES.get(d[0], d[0]))
        elif t == T_ERROR:
            print("Error:", ERRORS.get(d[0], d[0]))
        elif t == T_RESULT:
            _, s = strings(d)
            if s:
                print("Address:", " ".join(s))


VERBOSE = False


def main():
    global VERBOSE
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", help="serial port, e.g. COM6 or /dev/ttyUSB0")
    ap.add_argument("--ssid", help="network to join")
    ap.add_argument("--password", help="its password (asked for if left out; empty for an open network)")
    ap.add_argument("--scan", action="store_true", help="list the networks the unit can see")
    ap.add_argument("-v", "--verbose", action="store_true", help="also print the unit's log output")
    a = ap.parse_args()
    VERBOSE = a.verbose

    port = Port(a.port)
    info = [p for p in ask(port, C_INFO, timeout=2, tries=8) if p[0] == T_RESULT]
    if not info:
        sys.exit("No answer. Is the firmware running (press RST/EN once) and the port right? "
                 "Close any serial monitor that has the port open.")
    _, s = strings(info[0][1])
    print("Device:", " / ".join(s))
    show_state(ask(port, C_STATE))

    if a.scan:
        nets = [strings(d)[1] for t, d in ask(port, C_SCAN, timeout=20, tries=1) if t == T_RESULT]
        for n in nets:
            if len(n) >= 3:
                print(f"  {n[1]:>4} dBm  {'secured' if n[2] == 'YES' else 'open   '}  {n[0]}")

    if a.ssid:
        pw = a.password if a.password is not None else getpass.getpass(f"Password for '{a.ssid}': ")
        ss, pb = a.ssid.encode(), pw.encode()
        if not 1 <= len(ss) <= 32 or len(pb) > 63:
            sys.exit("SSID must be 1-32 bytes and the password at most 63")
        port.send(rpc(C_WIFI, bytes([len(ss)]) + ss + bytes([len(pb)]) + pb))
        print(f"Joining '{a.ssid}' ...")
        for t, d in port.packets(40):
            if t == T_STATE and d[0] == 3:
                continue
            if t == T_ERROR:
                sys.exit("Failed: " + ERRORS.get(d[0], str(d[0])) + " (it went back to its previous Wi-Fi)")
            if t == T_RESULT and d[0] == C_WIFI:
                _, urls = strings(d)
                print("Connected and saved. Open:", " ".join(urls))
                return
        sys.exit("No answer within 40 s")


if __name__ == "__main__":
    main()
