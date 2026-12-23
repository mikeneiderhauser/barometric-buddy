#!/usr/bin/env python3
"""Checks a running Barometric Buddy over HTTP. Standard library only.

    python tools/device_test.py <host>                    # read-only checks + request guards
    python tools/device_test.py <host> --sim              # + rule simulation (sends [SIM] notifications)
    python tools/device_test.py <host> --auth <password>  # + admin password and login lockout (30 s wait)

<host> is the device's IP address or barobuddy-<id>.local. Leave it out to use the BAROBUDDY_HOST
environment variable instead.

The default run changes nothing on the device: it reads the public endpoints and checks that requests
the device must refuse (foreign Host header, POST without X-PM, bad simulation input) are refused.
"""
import argparse
import base64
import os
import http.client
import json
import sys
import time

passed = failed = skipped = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"  ok    {name}")
    else:
        failed += 1
        print(f"  FAIL  {name}" + (f": {detail}" if detail else ""))
    return ok


def skip(name, why):
    global skipped
    skipped += 1
    print(f"  skip  {name} ({why})")


class Device:
    def __init__(self, host, password=None):
        self.host = host
        self.password = password

    def request(self, method, path, body=None, headers=None, host_header=None, auth=True, password=None):
        h = {"Host": host_header or self.host}
        if headers:
            h.update(headers)
        pw = password if password is not None else self.password
        if auth and pw:
            h["Authorization"] = "Basic " + base64.b64encode(f"admin:{pw}".encode()).decode()
        data = None
        if body is not None:
            data = json.dumps(body).encode()
            h["Content-Type"] = "application/json"
        c = http.client.HTTPConnection(self.host, 80, timeout=15)
        try:
            c.request(method, path, body=data, headers=h)
            r = c.getresponse()
            raw = r.read()
            return r.status, raw, dict(r.getheaders())
        finally:
            c.close()

    def json(self, path):
        status, raw, _ = self.request("GET", path)
        if status != 200:
            raise RuntimeError(f"GET {path}: HTTP {status}")
        return json.loads(raw)

    def post(self, path, body=None, xpm=True, **kw):
        headers = {"X-PM": "1"} if xpm else {}
        return self.request("POST", path, body=body if body is not None else {}, headers=headers, **kw)


def read_only(d):
    print("Read-only")
    s = d.json("/api/status")
    check("status: firmware and id", bool(s.get("fw")) and bool(s.get("id")), str(s.get("fw")))
    check("status: sensor ok", s.get("sensorOk") is True, s.get("sensor", ""))
    p = s.get("pressure")
    check("status: pressure plausible (300-1100 mbar)", p is not None and 300 <= p <= 1100, str(p))
    check("status: clock synced", s.get("timeValid") is True)
    check("status: rules listed", isinstance(s.get("rules"), list) and len(s["rules"]) > 0)
    check("status: no simulation running", not s.get("sim", {}).get("on"), str(s.get("sim")))
    u = s.get("upd", {})
    check("status: update check state", "status" in u and "newer" in u and u.get("repo"), str(u))

    h = d.json("/api/history?hours=6")
    n = len(h.get("t", []))
    check("history: arrays line up", all(len(h.get(k, [])) == n for k in ("p", "tc", "rh")), f"{n} points")
    check("history: has points", n > 0)
    check("history: times ascending", all(a < b for a, b in zip(h["t"], h["t"][1:])))

    pe = d.json("/api/peers")
    units = pe.get("units", [])
    check("peers: this unit first", bool(units) and units[0].get("self") is True and units[0].get("id") == s["id"])
    others = [u for u in units if not u.get("self")]
    print(f"        ({len(others)} other unit(s) heard)")

    ev = d.json("/api/events?limit=5").get("events")
    check("events: list, newest first", isinstance(ev, list) and len(ev) <= 5
          and all(a.get("t", 0) >= b.get("t", 0) for a, b in zip(ev, ev[1:]) if a.get("t") and b.get("t")),
          f"{len(ev or [])} shown")
    check("status: evSeq", isinstance(s.get("evSeq"), int))

    pt = d.json("/api/partitions")
    check("partitions: running slot and layout", pt.get("running") in ("app0", "app1") and pt.get("layout")
          and any(p.get("type") == "app" for p in pt.get("partitions", [])), f"{pt.get('running')}, {pt.get('layout')}")

    status, raw, _ = d.request("GET", "/api/export.csv?days=1")
    first = raw.split(b"\n", 1)[0].decode(errors="replace")
    check("export.csv: header", status == 200 and first.startswith("epoch,") and "pressure_mbar" in first, first)

    status, raw, _ = d.request("GET", "/api/docs")
    check("docs page", status == 200 and b"swagger" in raw.lower())
    c = http.client.HTTPConnection(d.host, 80, timeout=15)
    c.request("GET", "/api/openapi.yaml", headers={"Accept-Encoding": "gzip"})
    r = c.getresponse()
    body = r.read()
    c.close()
    if r.getheader("Content-Encoding") == "gzip":
        import gzip
        body = gzip.decompress(body)
    check("openapi.yaml", r.status == 200 and body.startswith(b"openapi:") and b"/api/sim" in body and b"/api/update/install" in body
          and b"/api/events" in body)

    if s.get("authRequired") and not d.password:
        skip("config: secrets masked", "admin password set; pass --auth")
    else:
        cfg = d.json("/api/config")
        check("config: secrets masked", cfg.get("wpass") == "" and isinstance(cfg.get("_has"), dict))
        check("config: rules present", isinstance(cfg.get("rules"), list))
    return s


def guards(d, s):
    print("Request guards (all must be refused; nothing changes)")
    status, _, _ = d.request("GET", "/api/config", host_header="evil.example")
    check("foreign Host header -> 403", status == 403, f"HTTP {status}")
    status, _, _ = d.post("/api/reboot", xpm=False)
    check("POST without X-PM (reboot) -> 403", status == 403, f"HTTP {status}")
    status, _, _ = d.post("/api/sim", {"rate": -9, "minutes": 1}, xpm=False)
    check("POST without X-PM (sim) -> 403", status == 403, f"HTTP {status}")
    if s.get("authRequired") and not d.password:
        skip("sim input checks", "admin password set; pass --auth")
        return
    status, _, _ = d.post("/api/sim", {"minutes": 5})
    check("sim with no values -> 400", status == 400, f"HTTP {status}")
    status, _, _ = d.post("/api/sim", {"rate": -99})
    check("sim out of range -> 400", status == 400, f"HTTP {status}")
    status, _, _ = d.post("/api/sim", {"rate": -2, "minutes": 500})
    check("sim too long -> 400", status == 400, f"HTTP {status}")
    s = d.json("/api/status")
    check("still no simulation running", not s.get("sim", {}).get("on"))
    status, _, _ = d.post("/api/update/install", xpm=False)
    check("POST without X-PM (update install) -> 403", status == 403, f"HTTP {status}")
    status, _, _ = d.post("/api/events/clear", xpm=False)
    check("POST without X-PM (events clear) -> 403", status == 403, f"HTTP {status}")
    if not s.get("upd", {}).get("newer"):
        status, _, _ = d.post("/api/update/install")
        check("update install with nothing newer -> 409", status == 409, f"HTTP {status}")


def simulation(d, s):
    print("Rule simulation (sends real notifications marked [SIM])")
    rule = next((r for r in s["rules"] if r.get("en") and r.get("type") == "rate" and not r.get("hold")), None)
    if not rule:
        skip("simulated rate alert", "no enabled rate rule without a hold time")
        return
    sign = 1 if rule["dir"] == "rise" else -1
    rate = round(sign * (rule["thr"] + 1.0), 2)
    print(f"        rule '{rule['name']}' ({rule['dir']} {rule['thr']} mbar/hr), simulating {rate:+} mbar/hr")
    status, _, _ = d.post("/api/sim", {"rate": rate, "minutes": 2})
    check("sim start -> 200", status == 200, f"HTTP {status}")
    s2 = {}
    for _ in range(15):  # the ntfy send takes a few seconds; other messages may come first
        time.sleep(2)
        s2 = d.json("/api/status")
        if rule["name"] in s2.get("notify", ""):
            break
    check("status shows the simulation", s2.get("sim", {}).get("on") is True and s2["sim"].get("rate") == rate,
          str(s2.get("sim")))
    r2 = next((r for r in s2["rules"] if r["id"] == rule["id"]), {})
    check("rule sees the simulated rate", r2.get("value") is not None and abs(r2["value"] - rate) < 0.01,
          str(r2.get("value")))
    check("rule is active", r2.get("active") is True)
    check("alert was dispatched", rule["name"] in s2.get("notify", ""), s2.get("notify", ""))
    status, _, _ = d.post("/api/sim", {"off": True})
    check("sim stop -> 200", status == 200, f"HTTP {status}")
    s3 = {}
    for _ in range(15):
        time.sleep(2)
        s3 = d.json("/api/status")
        if "cleared" in s3.get("notify", ""):
            break
    check("cleared message sent when the simulation ends", "cleared" in s3.get("notify", ""), s3.get("notify", ""))
    check("simulation off", not s3.get("sim", {}).get("on"))
    r3 = next((r for r in s3["rules"] if r["id"] == rule["id"]), {})
    real_alert = r3.get("active") and r3.get("value") is not None and abs(r3["value"]) >= rule["thr"]
    check("rule back to real readings", not r3.get("active") or real_alert, str(r3))


def auth(d):
    print("Admin password and login lockout (locks this address out for 30 s)")
    s = d.json("/api/status")
    if not s.get("authRequired"):
        skip("lockout", "no admin password set on the device")
        return
    status, _, _ = d.request("GET", "/api/config")
    check("right password -> 200", status == 200, f"HTTP {status}")
    status, _, _ = d.request("GET", "/api/config", auth=False)
    check("no password -> 401", status == 401, f"HTTP {status}")
    codes = [d.request("GET", "/api/config", password="wrong-" + str(i))[0] for i in range(5)]
    check("5 wrong passwords: 401 x4 then 429", codes == [401, 401, 401, 401, 429], str(codes))
    status, _, headers = d.request("GET", "/api/config")
    check("locked even with the right password", status == 429 and "Retry-After" in headers, f"HTTP {status}")
    print("        waiting 31 s for the lockout to end")
    time.sleep(31)
    status, _, _ = d.request("GET", "/api/config")
    check("unlocked after 30 s", status == 200, f"HTTP {status}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", nargs="?", default=os.environ.get("BAROBUDDY_HOST"),
                    help="device IP or barobuddy-<id>.local (default: $BAROBUDDY_HOST)")
    ap.add_argument("--sim", action="store_true", help="run the rule simulation test (sends notifications)")
    ap.add_argument("--auth", metavar="PASSWORD", help="admin password: also test auth and the lockout")
    a = ap.parse_args()
    if not a.host:
        ap.error("give the device address, or set BAROBUDDY_HOST")
    d = Device(a.host, a.auth)
    try:
        s = read_only(d)
        guards(d, s)
        if a.sim:
            simulation(d, s)
        if a.auth:
            auth(d)
    except (OSError, RuntimeError, ValueError) as e:
        check("device reachable", False, str(e))
    print(f"\n{passed} passed, {failed} failed, {skipped} skipped")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
