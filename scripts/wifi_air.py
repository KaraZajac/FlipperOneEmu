#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The shared Wi-Fi air around emulated Flipper Ones' MT7921 radios: what
each puts on a channel, the others on it hear.

    scripts/wifi_air.py [-n NAME]... [--beacon-channel CH] [--beacon-ssid S]
                        [--beacon-security open|wpa2] [--clients N]
                        [--no-clients] [--no-beacon] [--quiet]

Connects to each device's Wi-Fi air (devices/NAME/wifi-air.sock, from
`run --wifi-air`; "one" unless told) and is the medium between them: a frame
one device transmits on a channel (its {"tx": ...} line) is relayed to every
other device as a frame heard on that channel (an {"rx": ...} line), which a
chip sniffing the channel hears. With two or more devices this is how one
Flipper's radio hears another's.

So that a single device has an air to hear, the medium also hosts simulated
participants of its own on the test channel (--beacon-channel, 6 by default):

  - a test access point (--beacon-ssid, POMEGRANATE-TEST) that beacons,
    answers probes, and takes clients through open-system authentication and
    association. It is open by default; --beacon-security wpa2 makes it
    advertise WPA2 (the privacy bit and an RSN element), so a monitor and a
    blue detector see a secured network — it does not run the 4-way handshake,
    so clients still associate only to an open network;
  - a few reactive client devices (--clients, 3 by default) that probe with
    randomised MACs and no network name (as phones and laptops do now), join
    the test network, carry a little traffic, and — when a deauthentication
    is put on the air at them — drop and handshake back in. They are the
    shared-air equivalent of the in-C air (mt7921.c's air_stas[]): a monitor
    on the channel hears a populated network, not a lone beacon.

--no-clients drops the simulated clients; --no-beacon drops the medium's own
test network (any clients then join a device's own AP instead, e.g. a Flipper
running one). Both together is the bare relay, for two real devices that only
want to hear each other.

Each frame is logged by its source and what it is (a beacon, a probe, an
authentication, data), with its SSID where it has one. --quiet logs nothing.

This is scaffolding for POMEGRANATE (github.com/KaraZajac/POMEGRANATE): a
real shared air for the emulator to build the platform against. Standard
library only.
"""
import argparse
import json
import pathlib
import random
import selectors
import socket
import struct
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent

BROADCAST = b"\xff\xff\xff\xff\xff\xff"
TEST_BSSID = b"\x02\x00\x00\x50\x4f\x4d"        # locally administered, "POM"
# supported rates, as a beacon/probe/association carries them
RATES = bytes([1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x18, 0x30, 0x48])
# a WPA2-PSK RSN element body (version 1; CCMP group and pairwise ciphers; the
# PSK AKM; no RSN capabilities) — the same element the MT7921 model's WPA2 AP
# emits, so a monitor classifies a secured beacon as WPA2. The medium advertises
# it (--beacon-security wpa2) for the air picture; it does not implement the
# 4-way handshake, so clients associate only to the open form.
RSN_WPA2 = bytes([1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4,
                  1, 0, 0, 0x0f, 0xac, 2, 0, 0])


# ------------------------------------------------------------ 802.11 frames
def hdr(fc, a1, a2, a3, seq):
    """an 802.11 header: frame control, no duration, three addresses, @seq"""
    return (struct.pack("<HH", fc, 0) + a1 + a2 + a3 +
            struct.pack("<H", (seq & 0xfff) << 4))


def _net_body(ssid, channel, security="open"):
    """the fixed body and elements a beacon and a probe response share: an ESS
    @ssid on @channel, open or (security="wpa2") advertising WPA2 — the privacy
    bit set in the capability field and an RSN element appended"""
    ssid_b = ssid.encode()[:32] if isinstance(ssid, str) else ssid[:32]
    secured = security not in (None, "open")
    body = struct.pack("<Q", int(time.time() * 1_000_000))  # timestamp
    body += struct.pack("<H", 100)              # beacon interval (TU)
    body += struct.pack("<H", 0x0011 if secured else 0x0001)  # cap: ESS(+Privacy)
    body += bytes([0, len(ssid_b)]) + ssid_b    # SSID element
    body += RATES
    body += bytes([3, 1, channel])              # DS parameter set
    if secured:
        body += bytes([48, len(RSN_WPA2)]) + RSN_WPA2       # RSN element (WPA2)
    return body


def beacon(bssid, ssid, channel, seq, security="open"):
    """an 802.11 beacon frame: @ssid on @channel, open or WPA2 (security=)"""
    return (hdr(0x0080, BROADCAST, bssid, bssid, seq) +
            _net_body(ssid, channel, security))


def probe_resp(bssid, dst, ssid, channel, seq, security="open"):
    """a probe response to @dst: @ssid on @channel, open or WPA2 (security=)"""
    return (hdr(0x0050, dst, bssid, bssid, seq) +
            _net_body(ssid, channel, security))


def probe_req(sta, seq, channel, ssid=b"", wps=b""):
    """a probe request from @sta: for @ssid, or (empty) any network"""
    return (hdr(0x0040, BROADCAST, sta, BROADCAST, seq) +
            bytes([0, len(ssid)]) + ssid + RATES + bytes([3, 1, channel]) +
            wps)


def auth(dst, src, bssid, seq, authseq, status=0):
    """an open-system authentication frame (algorithm 0)"""
    return hdr(0x00b0, dst, src, bssid, seq) + struct.pack("<HHH", 0,
                                                           authseq, status)


def assoc_req(bssid, sta, ssid, seq, wps=b""):
    """@sta's association request to @bssid for @ssid"""
    ssid_b = ssid.encode()[:32] if isinstance(ssid, str) else ssid[:32]
    body = struct.pack("<HH", 0x0001, 10)       # capability, listen interval
    body += bytes([0, len(ssid_b)]) + ssid_b + RATES + wps
    return hdr(0x0000, bssid, sta, bssid, seq) + body


def assoc_resp(sta, bssid, aid, seq, status=0):
    """@bssid's association response to @sta: @status, the client's @aid"""
    body = struct.pack("<HHH", 0x0001, status, 0xc000 | aid) + RATES
    return hdr(0x0010, sta, bssid, bssid, seq) + body


def deauth(dst, src, bssid, seq, reason=7):
    """a deauthentication of @dst (its @reason)"""
    return hdr(0x00c0, dst, src, bssid, seq) + struct.pack("<H", reason)


def data_up(bssid, sta, seq, payload):
    """QoS data from client @sta to its AP (to the distribution system)"""
    return hdr(0x0188, bssid, sta, bssid, seq) + struct.pack("<H", 0) + payload


def data_down(sta, bssid, seq, payload):
    """QoS data from the AP to client @sta (from the distribution system)"""
    return hdr(0x0288, sta, bssid, bssid, seq) + struct.pack("<H", 0) + payload


def wps_str(kind, s):
    """a WPS attribute holding a string"""
    b = s.encode()
    return struct.pack(">HH", kind, len(b)) + b


def wps_elem(name, cat, sub):
    """a WPS element, as a client's probe/association carries it: its name
    (0x1011) and primary device type (0x1054, a category and subcategory) —
    what a monitor reads to say a phone from a laptop"""
    attrs = (struct.pack(">HH", 0x1054, 8) + struct.pack(">H", cat) +
             b"\x00\x50\xf2\x04" + struct.pack(">H", sub))
    attrs += wps_str(0x1011, name)
    body = b"\x00\x50\xf2\x04" + attrs
    return bytes([221, len(body)]) + body


def type_sub(f):
    """a frame's type (0 mgmt, 1 control, 2 data) and subtype"""
    return (f[0] >> 2) & 3, (f[0] >> 4) & 0xf


def addrs(f):
    """its first three addresses"""
    return f[4:10], f[10:16], f[16:22]


def net_open(f):
    """a beacon/probe-response's network is open (its privacy bit clear)"""
    return len(f) >= 36 and not (struct.unpack_from("<H", f, 34)[0] & 0x10)


def ie_ssid(ies):
    """the SSID element's value (bytes) from an element list, or None"""
    i = 0
    while i + 2 <= len(ies):
        eid, ln = ies[i], ies[i + 1]
        if eid == 0:
            return ies[i + 2:i + 2 + ln]
        i += 2 + ln
    return None


def rand_mac():
    """a random MAC a device probes under: locally administered, unicast"""
    b = bytearray(random.randbytes(6))
    b[0] = (b[0] | 0x02) & 0xfe
    return bytes(b)


# --------------------------------------------------------- the test network
class AP:
    """the medium's own access point: beacons, answers probes, and runs
    open-system authentication and association for the clients. Open by
    default; security="wpa2" advertises WPA2 in the beacon and probe response
    (for the air picture — it still does open-system auth, so with a secured
    network run --no-clients and leave associating to a device's own AP)"""
    name = "AP"

    def __init__(self, bssid, ssid, channel, dbm=-48, security="open"):
        self.bssid, self.ssid, self.channel = bssid, ssid, channel
        self.security = security
        self.band = 2 if channel > 14 else 1
        self.dbm, self.seq = dbm, 0
        self.clients = {}                       # MAC -> AID
        self.ups = {}                           # MAC -> uplink frames seen
        self.next_aid = 2
        self.next_beacon = 0.0
        self.tx = []

    def _seq(self):
        self.seq = (self.seq + 1) & 0xfff
        return self.seq

    def _emit(self, frame):
        self.tx.append((self.channel, self.band, self.dbm, frame))

    def next_due(self, now):
        return max(0.0, self.next_beacon - now)

    def tick(self, now):
        if now >= self.next_beacon:
            self._emit(beacon(self.bssid, self.ssid, self.channel,
                              self._seq(), self.security))
            self.next_beacon = now + 0.1

    def hear(self, f, ch, dbm, now):
        if ch != self.channel or len(f) < 24:
            return
        t, sub = type_sub(f)
        a1, a2, _ = addrs(f)
        if t == 0 and sub == 4:                 # probe request
            ssid = ie_ssid(f[24:])
            if ssid in (b"", None, self.ssid.encode()):
                self._emit(probe_resp(self.bssid, a2, self.ssid,
                                      self.channel, self._seq(),
                                      self.security))
        elif t == 0 and sub == 11 and a1 == self.bssid and len(f) >= 30:
            if struct.unpack_from("<HHH", f, 24)[1] == 1:   # auth request
                self._emit(auth(a2, self.bssid, self.bssid, self._seq(), 2, 0))
        elif t == 0 and sub == 0 and a1 == self.bssid:      # assoc request
            aid = self.clients.get(a2)
            if aid is None:
                aid, self.next_aid = self.next_aid, self.next_aid + 1
            self.clients[a2] = aid
            self._emit(assoc_resp(a2, self.bssid, aid, self._seq(), 0))
        elif t == 0 and sub in (10, 12):        # disassoc / deauth
            if a1 == BROADCAST and a2 == self.bssid:
                self.clients.clear()            # all our clients off
            self.clients.pop(a2 if a1 == self.bssid else a1, None)
        elif t == 2 and a1 == self.bssid and a2 in self.clients:  # uplink
            self.ups[a2] = self.ups.get(a2, 0) + 1
            if self.ups[a2] % 3 == 0:           # answer now and then
                self._emit(data_down(a2, self.bssid, self._seq(), bytes(64)))

    def drain(self):
        tx, self.tx = self.tx, []
        return tx


# ----------------------------------------------------------- client devices
SCAN, AUTHING, ASSOCING, UP = range(4)

# the kinds of client, each its WPS primary device type (category,
# subcategory, as the in-C air uses), signal, and how often it has traffic
KINDS = [
    {"model": "Phone",  "cat": 10, "sub": 5, "dbm": -55, "every": 1.5},
    {"model": "Laptop", "cat": 1,  "sub": 5, "dbm": -63, "every": 2.5},
    {"model": "Tablet", "cat": 1,  "sub": 9, "dbm": -58, "every": 2.0},
]


class Client:
    """a reactive station: probes (randomised MAC, no network name), joins an
    open network it hears, carries a little traffic, and drops and rejoins
    when deauthenticated"""

    def __init__(self, i, channel):
        k = KINDS[i % len(KINDS)]
        self.name = f"sim-{i}"
        self.ident = bytes([0x06, 0x4f, 0x4d, 0, 0, i + 1])   # its stable MAC
        self.model, self.cat, self.sub = k["model"], k["cat"], k["sub"]
        self.dbm, self.every = k["dbm"], k["every"]
        self.channel = channel
        self.band = 2 if channel > 14 else 1
        self.state = SCAN
        self.bssid = self.ssid = None
        self.seq = 0
        self.probe_mac = rand_mac()
        self.hold = 0.0                         # no (re)join before this
        self.timer = random.uniform(0.2, 0.8)   # next thing of its own
        self.bgprobe = 0.0
        self.tx = []

    def _seq(self):
        self.seq = (self.seq + 1) & 0xfff
        return self.seq

    def _emit(self, frame):
        self.tx.append((self.channel, self.band, self.dbm, frame))

    def wps(self):
        return wps_elem(self.model, self.cat, self.sub)

    def next_due(self, now):
        return max(0.0, self.timer - now)

    def tick(self, now):
        if now < self.timer:
            return
        if self.state == SCAN:                  # look around (fresh MAC)
            self.probe_mac = rand_mac()
            self._emit(probe_req(self.probe_mac, self._seq(), self.channel,
                                 wps=self.wps()))
            self.timer = now + random.uniform(1.5, 2.5)
        elif self.state in (AUTHING, ASSOCING):  # a step went unanswered
            self.state = SCAN
            self.bssid = self.ssid = None
            self.timer = now + random.uniform(0.5, 1.5)
        elif self.state == UP:                  # traffic, a background scan
            self._emit(data_up(self.bssid, self.ident, self._seq(), bytes(64)))
            if random.random() < 0.5:
                self._emit(data_up(self.bssid, self.ident, self._seq(),
                                   bytes(64)))
            self.timer = now + self.every * random.uniform(0.8, 1.2)
            if now >= self.bgprobe:
                self._emit(probe_req(rand_mac(), self._seq(), self.channel,
                                     wps=self.wps()))
                self.bgprobe = now + random.uniform(4.0, 7.0)

    def hear(self, f, ch, dbm, now):
        if ch != self.channel or len(f) < 24:
            return
        t, sub = type_sub(f)
        a1, a2, _ = addrs(f)
        if t == 0 and sub in (8, 5):            # beacon / probe response
            if self.state == SCAN and now >= self.hold and net_open(f):
                ssid = ie_ssid(f[36:])
                if ssid:
                    self.bssid, self.ssid, self.state = bytes(a2), ssid, AUTHING
                    self.timer = now + 1.5      # a deadline to fall back
                    self._emit(auth(self.bssid, self.ident, self.bssid,
                                    self._seq(), 1, 0))
        elif (t == 0 and sub == 11 and self.state == AUTHING and
              a1 == self.ident and a2 == self.bssid and len(f) >= 30):
            _, aseq, status = struct.unpack_from("<HHH", f, 24)
            if aseq == 2 and status == 0:
                self.state = ASSOCING
                self.timer = now + 1.5
                self._emit(assoc_req(self.bssid, self.ident, self.ssid,
                                     self._seq(), wps=self.wps()))
        elif (t == 0 and sub == 1 and self.state == ASSOCING and
              a1 == self.ident and a2 == self.bssid and len(f) >= 28):
            if struct.unpack_from("<HH", f, 24)[1] == 0:    # success
                self.state, self.hold = UP, 0.0
                self.timer = now + random.uniform(0.3, 0.8)
                self.bgprobe = now + random.uniform(2.0, 4.0)
        elif t == 0 and sub in (10, 12):        # disassoc / deauth at us
            mine = a1 == self.ident or (a1 == BROADCAST and a2 == self.bssid)
            if self.state != SCAN and mine:
                self.state = SCAN
                self.bssid = self.ssid = None
                self.hold = now + random.uniform(1.0, 3.0)
                self.timer = self.hold          # a backoff, then look again

    def drain(self):
        tx, self.tx = self.tx, []
        return tx


# ------------------------------------------------------------- the medium
def describe(frame):
    """a short human label for an 802.11 frame, with its SSID if any"""
    if len(frame) < 10:
        return "runt"
    ftype, sub = type_sub(frame)
    if ftype == 0:                              # management
        names = {8: "beacon", 5: "probe-resp", 4: "probe-req",
                 11: "auth", 0: "assoc-req", 1: "assoc-resp",
                 12: "deauth", 10: "disassoc"}
        label = names.get(sub, f"mgmt-{sub}")
        ssid = mgmt_ssid(frame, sub)
        return f"{label} {ssid}" if ssid is not None else label
    if ftype == 1:
        return {11: "rts", 12: "cts", 13: "ack", 9: "block-ack"}.get(
            sub, f"ctrl-{sub}")
    return "qos-data" if sub & 8 else "data"


def mgmt_ssid(frame, sub):
    """the SSID element of a beacon / probe, '' for the wildcard; else None"""
    if sub in (8, 5):                           # beacon, probe-resp
        ies = frame[36:]                        # after the 12-byte fixed body
    elif sub == 4:                              # probe-req
        ies = frame[24:]
    else:
        return None
    ssid = ie_ssid(ies)
    if ssid is None:
        return None
    return "<" + ssid.decode("ascii", "replace") + ">"


def connect(name):
    """connect to a device's Wi-Fi air socket, waiting for it to appear"""
    path = ROOT / "devices" / name / "wifi-air.sock"
    while True:
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(str(path))
            s.setblocking(False)
            return s
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.2)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-n", "--name", action="append", dest="names",
                    metavar="NAME", help="a device (devices/NAME); "
                    "repeat for several; \"one\" unless told")
    ap.add_argument("--beacon-channel", type=int, default=6, metavar="CH",
                    help="the test network's channel (6 unless told)")
    ap.add_argument("--beacon-ssid", default="POMEGRANATE-TEST", metavar="S",
                    help="the test network's SSID")
    ap.add_argument("--beacon-security", choices=("open", "wpa2"),
                    default="open", metavar="S",
                    help="the test network's security (open unless told; wpa2 "
                    "advertises WPA2 for the air picture, no 4-way handshake)")
    ap.add_argument("--clients", type=int, default=3, metavar="N",
                    help="simulated client devices (3 unless told); each "
                    "joins an open network on the channel, the medium's or "
                    "a device's own AP")
    ap.add_argument("--no-clients", action="store_true",
                    help="no simulated clients")
    ap.add_argument("--no-beacon", action="store_true",
                    help="no test network of the medium's own")
    ap.add_argument("--quiet", action="store_true", help="log nothing")
    args = ap.parse_args()
    names = args.names or ["one"]

    parts = []
    if not args.no_beacon:
        parts.append(AP(TEST_BSSID, args.beacon_ssid, args.beacon_channel,
                        security=args.beacon_security))
    if not args.no_clients:
        parts += [Client(i, args.beacon_channel)
                  for i in range(max(0, args.clients))]

    sel = selectors.DefaultSelector()
    socks = {}                                  # name -> socket
    bufs = {}                                   # name -> bytes
    for name in names:
        s = connect(name)
        socks[name] = s
        bufs[name] = b""
        sel.register(s, selectors.EVENT_READ, name)
    if not args.quiet:
        bits = []
        if not args.no_beacon:
            sec = ("" if args.beacon_security == "open"
                   else f" ({args.beacon_security})")
            bits.append(f"beaconing <{args.beacon_ssid}>{sec} on channel "
                        f"{args.beacon_channel}")
        nclients = sum(isinstance(p, Client) for p in parts)
        if nclients:
            bits.append(f"{nclients} client{'s' if nclients != 1 else ''} "
                        f"on channel {args.beacon_channel}")
        what = ", ".join(bits) or "the bare relay"
        print(f"wifi_air: the medium for {', '.join(names)}; {what}",
              flush=True)

    def log(src, inner):
        if args.quiet:
            return
        try:
            frame = bytes.fromhex(inner.get("payload", ""))
        except ValueError:
            frame = b""
        print(f"  {src:>8} ch{inner.get('ch', '?'):<3} "
              f"{inner.get('dbm', '?')} dBm  {describe(frame)}", flush=True)

    def emit(src, ch, band, dbm, frame, now):
        """@src put @frame on @ch: every other device on it hears it, as do
        the medium's own participants"""
        inner = {"ch": ch, "band": band, "dbm": dbm, "payload": frame.hex()}
        line = (json.dumps({"rx": inner}) + "\n").encode()
        for nm, s in socks.items():
            if nm != src:
                try:
                    s.sendall(line)
                except OSError:
                    pass
        for p in parts:
            if p is not src:
                p.hear(frame, ch, dbm, now)
        log(src if isinstance(src, str) else src.name, inner)

    def pump(now):
        """deliver everything the participants have queued, and whatever that
        makes them answer, until the air is quiet"""
        for _ in range(16):
            pend = [(p, fr) for p in parts for fr in p.drain()]
            if not pend:
                return
            for p, (ch, band, dbm, frame) in pend:
                emit(p, ch, band, dbm, frame, now)

    while True:
        now = time.monotonic()
        timeout = None
        if parts:
            timeout = min((p.next_due(now) for p in parts), default=None)
        for key, _ in sel.select(timeout=timeout):
            name = key.data
            try:
                data = key.fileobj.recv(65536)
            except (BlockingIOError, InterruptedError):
                continue
            except OSError:
                data = b""
            if not data:                        # the device went away
                sel.unregister(key.fileobj)
                key.fileobj.close()
                del socks[name]
                if not socks:
                    return
                continue
            bufs[name] += data
            while b"\n" in bufs[name]:
                raw, bufs[name] = bufs[name].split(b"\n", 1)
                if not raw.strip():
                    continue
                try:
                    msg = json.loads(raw)
                except ValueError:
                    continue
                inner = msg.get("tx")
                if not isinstance(inner, dict):
                    continue
                try:
                    frame = bytes.fromhex(inner.get("payload", ""))
                except ValueError:
                    continue
                emit(name, inner.get("ch", 0), inner.get("band", 1),
                     inner.get("dbm", -40), frame, now)
        now = time.monotonic()
        for p in parts:
            p.tick(now)
        pump(now)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
