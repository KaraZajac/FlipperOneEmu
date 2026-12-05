#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The shared Bluetooth LE air around emulated Flipper Ones' MT7921 radios:
what each advertises, the others' LE scans hear; and a scene of devices
near them that advertise as real ones do.

    scripts/bt_air.py [-n NAME]... [--scene default|none] [--rotate S]
                      [--spam apple|android|windows|samsung|all] [--quiet]
    scripts/bt_air.py --selftest        its scene and spam, no device

Connects to each device's Bluetooth air (devices/NAME/bt-air.sock, from
`run --bt-air`; "one" unless told) and is the medium between them: what one
device advertises (its {"tx": ...} lines, a PDU each advertising interval,
as its host set it) is relayed to every other device as heard ({"rx":
...}), which its LE scan reports. Two Flippers: one advertises, the other's
scan hears it.

The scene (--scene default), each at its own interval and signal:
  - an iPhone: Apple's Continuity, Nearby Info, from a resolvable private
    address that rotates (--rotate, 900 s as iOS's);
  - AirPods, their case open: Proximity Pairing (their model, batteries);
  - an AirTag away from its owner: Find My's offline finding, its public
    key's bytes in its static random address and in its data;
  - an iBeacon (a UUID, major, minor, its signal at 1 m);
  - Eddystone: a URL beacon and a UID one;
  - headphones in pairing mode: Google Fast Pair, their model ID;
  - a mouse: Microsoft Swift Pair, its name;
  - a Samsung SmartTag and a Tile;
  - a heart-rate strap: connectable, its Heart Rate service, its name.

--spam adds a "BLE spam", as a Flipper Zero's: each PDU from a new random
address, every 20 to 50 ms: Apple's Nearby Action setup pop-ups and
Proximity Pairing ones, Fast Pair model IDs, Swift Pair names, Samsung's
buds and watches.

Its scripts/bt_sniff.py's classifier tells each kind. Standard library only.
"""
import argparse
import heapq
import json
import os
import pathlib
import random
import selectors
import socket
import struct
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bt_sniff as bs                   # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
APPLE, MICROSOFT, SAMSUNG = 0x004c, 0x0006, 0x0075
IND, SCAN_IND, NONCONN = 0, 2, 3        # PDU types: connectable, scannable,
                                        # neither


# ------------------------------------------------------------- AD structures
def ad(t, v):
    return bytes([len(v) + 1, t]) + v


def flags(v=0x06):
    """its flags: LE general discoverable, no BR/EDR (0x06; a phone's 0x1a)"""
    return ad(0x01, bytes([v]))


def name(s):
    return ad(0x09, s.encode())


def mfr(company, d):
    return ad(0xff, struct.pack("<H", company) + d)


def svc16(*uuids):
    return ad(0x03, b"".join(struct.pack("<H", u) for u in uuids))


def svcdata(uuid, d):
    return ad(0x16, struct.pack("<H", uuid) + d)


def txpower(dbm):
    return ad(0x0a, bytes([dbm & 0xff]))


# ------------------------------------------------------------- addresses
def rpa():
    """a resolvable private address (its top bits 01), as a phone's"""
    b = bytearray(random.randbytes(6))
    b[0] = (b[0] & 0x3f) | 0x40
    return bytes(b)


def static():
    """a static random address (its top bits 11)"""
    b = bytearray(random.randbytes(6))
    b[0] |= 0xc0
    return bytes(b)


def nrpa():
    """a non-resolvable private address (its top bits 00): a spam's"""
    b = bytearray(random.randbytes(6))
    b[0] &= 0x3f
    return bytes(b)


def mac_str(a):
    return ":".join(f"{b:02x}" for b in a)


# ------------------------------------------------------------- the scene
class Adv:
    """one advertiser: what it is (@kind), its address (@addr; @rotate a
    new one each so many seconds: @fresh makes it and its data), its data
    and scan response, its PDU type, interval and signal"""

    def __init__(self, kind, fresh, pdu=NONCONN, every=1.0, rssi=-65,
                 rotate=None):
        self.kind, self.fresh = kind, fresh
        self.pdu, self.every, self.rssi, self.rotate = pdu, every, rssi, rotate
        self.addr, self.data, self.rsp = fresh()
        self.rotated = 0
        self.next_rotate = None

    def line(self, now):
        """its next PDU, as the air brings it"""
        if self.rotate:
            if self.next_rotate is None:
                self.next_rotate = now + self.rotate
            elif now >= self.next_rotate:
                self.addr, self.data, self.rsp = self.fresh()
                self.rotated += 1
                self.next_rotate = now + self.rotate
        return {"rx": {"addr": mac_str(self.addr), "random": 1,
                       "type": self.pdu, "data": self.data.hex(),
                       "rsp": self.rsp.hex(),
                       "rssi": self.rssi + random.randint(-3, 3)}}


def iphone():
    # Nearby Info (0x10): its status and action, an authentication tag
    return rpa(), flags(0x1a) + mfr(APPLE, bytes([0x10, 0x05, 0x01, 0x18]) +
                                    random.randbytes(3)), b""


def airpods():
    # Proximity Pairing (0x07, 25 octets): its prefix, model (AirPods Pro,
    # 0x200e), status, batteries (left, right; case), lid, colour, then its
    # encrypted part
    return rpa(), mfr(APPLE, bytes([0x07, 0x19, 0x01, 0x0e, 0x20, 0x55, 0x88,
                                    0x10, 0x05, 0x00, 0x00]) +
                      random.randbytes(16)), b""


def airtag():
    # Find My's offline finding (0x12, 25 octets): its status, the public
    # key's bytes 6 to 27, the top bits of its first, a hint; the key's
    # first 6 bytes its static address
    key = bytearray(random.randbytes(28))
    key[0] |= 0xc0
    return bytes(key[:6]), mfr(APPLE, bytes([0x12, 0x19, 0x10]) +
                               bytes(key[6:28]) +
                               bytes([key[0] >> 6, 0x00])), b""


IBEACON_UUID = bytes.fromhex("504f4d454752414e4154452d42434e31")
TAG_NS = bytes.fromhex("504f4d4547524e41544500")[:10]


def ibeacon():
    return static(), flags() + mfr(APPLE, b"\x02\x15" + IBEACON_UUID +
                                   struct.pack(">HHb", 1, 2, -59)), b""


def eddystone_url():
    # an Eddystone-URL frame: its TX power at 0 m, "https://", the URL with
    # ".com" (0x07) for short
    return static(), flags() + svc16(0xfeaa) + svcdata(
        0xfeaa, bytes([0x10, 0xeb, 0x03]) + b"example" + bytes([0x07])), b""


def eddystone_uid():
    return static(), flags() + svc16(0xfeaa) + svcdata(
        0xfeaa, bytes([0x00, 0xee]) + TAG_NS +
        bytes.fromhex("000000000001") + b"\x00\x00"), b""


def fastpair():
    # Google Fast Pair, discoverable: its model ID; its TX power
    return rpa(), flags() + svcdata(0xfe2c, bytes([0x2d, 0x7a, 0x23])) + \
        txpower(-10), b""


def swiftpair():
    # Microsoft Swift Pair: its scenario (3), a reserved octet, the RSSI
    # octet, its display name
    return static(), flags() + mfr(MICROSOFT, b"\x03\x00\x80" +
                                   b"Air Mouse"), b""


def smarttag():
    return static(), svcdata(0xfd5a, bytes([0x10, 0x46, 0x00]) +
                             random.randbytes(17)), b""


def tile():
    return static(), flags() + svc16(0xfeed) + svcdata(
        0xfeed, bytes([0x02, 0x00]) + random.randbytes(8)), b""


def heartrate():
    return static(), flags() + svc16(0x180d, 0x180f) + name("HR Strap"), \
        txpower(4)


def scene(rotate=900.0):
    """the devices near the Flipper, as they advertise"""
    return [
        Adv("iphone", iphone, NONCONN, 0.3, -62, rotate),
        Adv("airpods", airpods, NONCONN, 0.25, -50, rotate),
        Adv("airtag", airtag, NONCONN, 2.0, -74, rotate),
        Adv("ibeacon", ibeacon, NONCONN, 1.0, -66),
        Adv("eddystone-url", eddystone_url, NONCONN, 1.0, -68),
        Adv("eddystone-uid", eddystone_uid, NONCONN, 1.0, -69),
        Adv("fastpair", fastpair, IND, 0.25, -58, rotate),
        Adv("swiftpair", swiftpair, IND, 0.3, -60),
        Adv("smarttag", smarttag, NONCONN, 2.0, -72, rotate),
        Adv("tile", tile, IND, 1.0, -75),
        Adv("heartrate", heartrate, IND, 0.5, -64),
    ]


# ------------------------------------------------------------- a spam
# Apple's Nearby Action codes that raise a setup pop-up, and Proximity
# Pairing models; Fast Pair model IDs; Swift Pair names
ACTIONS = (0x01, 0x06, 0x09, 0x0b, 0x0d, 0x13, 0x19, 0x1e, 0x20, 0x24,
           0x27, 0x2b, 0x2f)
MODELS = (0x0e20, 0x0a20, 0x0f20, 0x1320, 0x1420, 0x0220, 0x0320)
FP_MODELS = (0x2d7a23, 0x0e30c3, 0x72ef8d, 0x8b66ab, 0x003000)
SWIFT_NAMES = ("Keyboard", "Headset", "Speaker", "Earbuds", "Pen")


def spam_pdu(kinds):
    """one spam PDU: (its kind, a new address, its data)"""
    k = random.choice(kinds)
    if k == "apple":
        if random.random() < 0.5:
            return "apple-action", nrpa(), mfr(APPLE, bytes(
                [0x0f, 0x05, 0xc1, random.choice(ACTIONS)]) +
                random.randbytes(3))
        return "airpods", nrpa(), mfr(APPLE, bytes([0x07, 0x19, 0x07]) +
                                      struct.pack("<H", random.choice(MODELS))
                                      + bytes([0x55, 0x88, 0x10, 0x05, 0, 0])
                                      + random.randbytes(16))
    if k == "android":
        return "fastpair", nrpa(), flags() + svcdata(
            0xfe2c, random.choice(FP_MODELS).to_bytes(3, "big")) + txpower(-10)
    if k == "windows":
        return "swiftpair", nrpa(), flags() + mfr(
            MICROSOFT, b"\x03\x00\x80" + random.choice(SWIFT_NAMES).encode())
    return "samsung", nrpa(), flags() + mfr(SAMSUNG, bytes(
        [0x42, 0x09, 0x81, 0x02, 0x14, 0x15, 0x03, 0x21, 0x01, 0x09]) +
        random.randbytes(4))


# ------------------------------------------------------------- the medium
def connect(name):
    """connect to a device's Bluetooth air socket, waiting for it"""
    path = ROOT / "devices" / name / "bt-air.sock"
    while True:
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(str(path))
            s.setblocking(False)
            return s
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.2)


def selftest():
    random.seed(9)
    ok = True

    def check(what, cond, why=""):
        nonlocal ok
        ok &= bool(cond)
        print(f"  {'ok  ' if cond else 'FAIL'}  {what}" +
              (f": {why}" if why and not cond else ""))

    sc = scene(rotate=1.0)
    kinds = {a.kind: bs.kind_of(bs.ads(a.data)) for a in sc}
    check("each of the scene's advertisers is told for what it is from its "
          "data (bt_sniff's classifier)",
          all(k == v for k, v in kinds.items()), str(kinds))
    check("... each one's data and scan response within 31 octets",
          all(len(a.data) <= 31 and len(a.rsp) <= 31 for a in sc))
    tag = next(a for a in sc if a.kind == "airtag")
    check("the AirTag's static random address is its key's first bytes "
          "(top bits 11), its data the rest",
          tag.addr[0] >> 6 == 3 and tag.data[4:7] == bytes([0x12, 0x19, 0x10]))
    ph = next(a for a in sc if a.kind == "iphone")
    first = ph.addr
    ph.line(0.0)
    ph.line(1.5)
    check("the iPhone's resolvable private address (top bits 01) rotates",
          first[0] >> 6 == 1 and ph.addr != first and ph.addr[0] >> 6 == 1
          and ph.rotated == 1)
    ib = bs.ads(next(a for a in sc if a.kind == "ibeacon").data)
    co, d = bs.mfrs(ib)[0]
    url = bs.ads(next(a for a in sc if a.kind == "eddystone-url").data)
    check("the iBeacon's UUID, major and minor; the Eddystone-URL's URL",
          co == APPLE and d[2:18] == IBEACON_UUID and
          struct.unpack(">HH", d[18:22]) == (1, 2) and
          bs.eddystone_url(bs.svcdata(url)[0xfeaa]) == "https://example.com")
    pdus = [spam_pdu(["apple", "android", "windows", "samsung"])
            for _ in range(60)]
    check("a spam: each PDU from a new address (non-resolvable: top bits "
          "00), told for what it is",
          len({p[1] for p in pdus}) == 60 and
          all(p[1][0] >> 6 == 0 for p in pdus) and
          all(bs.kind_of(bs.ads(p[2])) == p[0] for p in pdus))
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-n", "--name", action="append", dest="names",
                    metavar="NAME", help="a device (devices/NAME); repeat "
                    "for several; \"one\" unless told")
    ap.add_argument("--scene", choices=("default", "none"), default="default",
                    help="the devices near them that advertise (default: the "
                    "scene above; none: the bare relay)")
    ap.add_argument("--rotate", type=float, default=900.0, metavar="S",
                    help="how often the phones', earbuds' and tags' private "
                    "addresses change (900 s unless told)")
    ap.add_argument("--spam", choices=("apple", "android", "windows",
                                       "samsung", "all"),
                    help="a BLE spam too, as a Flipper Zero's")
    ap.add_argument("--quiet", action="store_true", help="log nothing")
    ap.add_argument("--selftest", action="store_true",
                    help="its scene and spam checked, no device")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    names = args.names or ["one"]
    advs = scene(args.rotate) if args.scene == "default" else []
    spam = (["apple", "android", "windows", "samsung"] if args.spam == "all"
            else [args.spam] if args.spam else [])

    sel = selectors.DefaultSelector()
    socks, bufs = {}, {}
    for nm in names:
        s = connect(nm)
        socks[nm], bufs[nm] = s, b""
        sel.register(s, selectors.EVENT_READ, nm)

    def say(line):
        if not args.quiet:
            print(line, flush=True)

    say(f"bt_air: the medium for {', '.join(names)}; " +
        (f"{len(advs)} advertisers near them" if advs else "no scene") +
        (f", a {args.spam} spam" if spam else ""))
    for a in advs:
        say(f"  scene {a.kind:<14} {mac_str(a.addr)}  every {a.every} s, "
            f"{a.rssi} dBm")

    def send(line, but=None):
        raw = (json.dumps(line) + "\n").encode()
        for nm, s in socks.items():
            if nm != but:
                try:
                    s.sendall(raw)
                except OSError:
                    pass

    due = [(random.uniform(0, a.every), i) for i, a in enumerate(advs)]
    heapq.heapify(due)
    t0 = time.monotonic()
    spam_next, spam_n, spam_said = t0, 0, t0
    heard = {}                                  # a device's PDUs, by address
    while socks:
        now = time.monotonic()
        waits = [due[0][0] + t0 - now] if due else []
        if spam:
            waits.append(spam_next - now)
        for key, _ in sel.select(timeout=max(0.0, min(waits))
                                 if waits else None):
            nm = key.data
            try:
                data = key.fileobj.recv(65536)
            except (BlockingIOError, InterruptedError):
                continue
            except OSError:
                data = b""
            if not data:                        # the device went away
                sel.unregister(key.fileobj)
                key.fileobj.close()
                del socks[nm]
                continue
            bufs[nm] += data
            while b"\n" in bufs[nm]:
                raw, bufs[nm] = bufs[nm].split(b"\n", 1)
                try:
                    tx = json.loads(raw).get("tx")
                except ValueError:
                    continue
                if not isinstance(tx, dict):
                    continue
                key2 = (nm, tx.get("addr"), tx.get("data"))
                if key2 not in heard:           # (a new advertisement:
                    heard[key2] = 0             # logged once)
                    kind = bs.kind_of(bs.ads(bytes.fromhex(
                        tx.get("data", ""))))
                    say(f"  {nm} advertises {tx.get('addr')} type "
                        f"{tx.get('type')} ({kind}): {tx.get('data')}" +
                        (f" / {tx.get('rsp')}" if tx.get("rsp") else ""))
                heard[key2] += 1
                send({"rx": dict(tx, rssi=-45 + random.randint(-3, 3))},
                     but=nm)
        now = time.monotonic()
        while due and due[0][0] + t0 <= now:
            at, i = heapq.heappop(due)
            send(advs[i].line(now - t0))
            heapq.heappush(due, (at + advs[i].every *
                                 random.uniform(0.95, 1.05), i))
        while spam and spam_next <= now:
            kind, addr, d = spam_pdu(spam)
            send({"rx": {"addr": mac_str(addr), "random": 1,
                         "type": NONCONN, "data": d.hex(),
                         "rssi": -48 + random.randint(-4, 4)}})
            spam_n += 1
            spam_next += random.uniform(0.02, 0.05)
        if spam and now - spam_said >= 5.0:
            say(f"  spam: {spam_n} PDUs, each from its own address")
            spam_said = now
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
