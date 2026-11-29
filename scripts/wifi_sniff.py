#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""What a Wi-Fi monitor interface hears, summed up: run in Flipper OS (root,
standard library only) by linux_check.py, sent in over the console.

    wifi_sniff.py IFACE SECONDS

It reads every frame off a packet socket on IFACE, as the Wi-Fi Scanner app
does, for SECONDS, and prints one line per finding, "key value...":

    frames N                     all of them
    bss BSSID SSID               each network's beacon
    beacons BSSID N
    from ADDR KIND N             frames each transmitter sent, by kind
                                 (probe, auth, assoc, assoc-resp,
                                 disassoc, data, null, asleep, ba,
                                 protected, retry)
    to ADDR N                    data each station was sent (addr1)
    name ADDR NAME               WPS's (0x1011) or Wi-Fi Direct's device name
    kind ADDR CAT SUB            ... and its primary device type
    signal ADDR DBM              radiotap's antenna signal, the mean
    rate KIND N                  data by its PHY: legacy, ht, vht, he
    freq MHZ                     radiotap's channel
"""
import collections
import socket
import struct
import sys
import time

# radiotap's fields, by bit: (alignment, size)
FIELDS = {0: (8, 8), 1: (1, 1), 2: (1, 1), 3: (2, 4), 4: (2, 2), 5: (1, 1),
          6: (1, 1), 7: (2, 2), 8: (2, 2), 9: (2, 2), 10: (1, 1), 11: (1, 1),
          12: (1, 1), 13: (1, 1), 14: (2, 2), 15: (2, 2), 16: (1, 1),
          17: (1, 1), 18: (4, 8), 19: (1, 3), 20: (4, 8), 21: (2, 12),
          22: (8, 12), 23: (2, 12)}


def radiotap(pkt):
    """(its length, the antenna signal, the channel's MHz, the PHY)"""
    length, present = struct.unpack_from("<HI", pkt, 2)
    words = [present]
    while words[-1] & 1 << 31:
        words.append(struct.unpack_from("<I", pkt, 4 + 4 * len(words))[0])
    at, signal, freq = 4 + 4 * len(words), None, None
    phy = "legacy"
    for bit in range(24):
        if not present & 1 << bit:
            continue
        align, size = FIELDS[bit]
        at = (at + align - 1) // align * align
        if bit == 3:
            freq = struct.unpack_from("<H", pkt, at)[0]
        elif bit == 5:
            signal = struct.unpack_from("<b", pkt, at)[0]
        elif bit == 19:
            phy = "ht"
        elif bit == 21:
            phy = "vht"
        elif bit == 23:
            phy = "he"
        at += size
    return length, signal, freq, phy


def mac(b):
    return ":".join(f"{x:02x}" for x in b)


def ies(body):
    while len(body) >= 2:
        n = body[1]
        yield body[0], body[2:2 + n]
        body = body[2 + n:]


def wps_attrs(v):
    while len(v) >= 4:
        kind, n = struct.unpack_from(">HH", v)
        yield kind, v[4:4 + n]
        v = v[4 + n:]


def who(body):
    """(name, (category, subcategory)) from WPS's or Wi-Fi Direct's
    elements"""
    name, kind = None, None
    for eid, v in ies(body):
        if eid != 221 or len(v) < 4:
            continue
        if v[:4] == b"\x00\x50\xf2\x04":
            for t, a in wps_attrs(v[4:]):
                if t == 0x1011:
                    name = a.decode(errors="replace")
                elif t == 0x1054 and len(a) == 8:
                    kind = struct.unpack(">H4xH", a)
        elif v[:4] == b"\x50\x6f\x9a\x09":
            p = v[4:]
            while len(p) >= 3:
                t, n = p[0], struct.unpack_from("<H", p, 1)[0]
                a = p[3:3 + n]
                if t == 13 and len(a) >= 17:
                    kind = struct.unpack(">H4xH", a[8:16])
                    for k, s in wps_attrs(a[17 + 8 * a[16]:]):
                        if k == 0x1011:
                            name = s.decode(errors="replace")
                p = p[3 + n:]
    return name, kind


def main():
    iface, secs = sys.argv[1], float(sys.argv[2])
    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3))
    s.bind((iface, 0))
    s.settimeout(0.2)
    frames, bss, beacons = 0, {}, collections.Counter()
    sent, to = collections.Counter(), collections.Counter()
    names, kinds, rates, freqs = {}, {}, collections.Counter(), set()
    signals = collections.defaultdict(list)
    end = time.time() + secs
    while time.time() < end:
        try:
            pkt = s.recv(65536)
        except socket.timeout:
            continue
        try:
            n, signal, freq, phy = radiotap(pkt)
        except struct.error:
            continue
        f = pkt[n:]
        if len(f) < 10:
            continue
        frames += 1
        freqs.add(freq)
        fc = f[0] | f[1] << 8
        kind, sub, flags = fc >> 2 & 3, fc >> 4 & 15, f[1]
        if kind == 1:                       # control: a Block Ack's TA
            if sub == 9 and len(f) >= 16:
                sent[mac(f[10:16]), "ba"] += 1
                signals[mac(f[10:16])].append(signal)
            continue
        if len(f) < 24:
            continue
        a1, a2 = mac(f[4:10]), mac(f[10:16])
        if signal is not None:
            signals[a2].append(signal)
        if flags & 0x08:
            sent[a2, "retry"] += 1
        if flags & 0x40:
            sent[a2, "protected"] += 1
        if kind == 0:
            if sub == 8:
                beacons[a2] += 1
                ssid = dict(ies(f[36:])).get(0, b"")
                bss[a2] = ssid.decode(errors="replace")
                continue
            what = {4: "probe", 11: "auth", 0: "assoc", 1: "assoc-resp",
                    10: "disassoc", 12: "deauth"}.get(sub)
            if what:
                sent[a2, what] += 1
            if sub in (0, 4):
                name, k = who(f[24 + (4 if sub == 0 else 0):])
                if name:
                    names[a2] = name
                if k:
                    kinds[a2] = k
        elif kind == 2:
            if sub in (4, 12):
                sent[a2, "asleep" if flags & 0x10 else "null"] += 1
            else:
                sent[a2, "data"] += 1
                to[a1] += 1
                rates[phy] += 1
    print("frames", frames)
    for b, ssid in sorted(bss.items()):
        print("bss", b, ssid)
        print("beacons", b, beacons[b])
    for (a, what), n in sorted(sent.items()):
        print("from", a, what, n)
    for a, n in sorted(to.items()):
        print("to", a, n)
    for a, name in sorted(names.items()):
        print("name", a, name)
    for a, (cat, sub) in sorted(kinds.items()):
        print("kind", a, cat, sub)
    for a, v in sorted(signals.items()):
        v = [x for x in v if x is not None]
        if v:
            print("signal", a, round(sum(v) / len(v)))
    for k, n in sorted(rates.items()):
        print("rate", k, n)
    for x in sorted(f for f in freqs if f):
        print("freq", x)


if __name__ == "__main__":
    main()
