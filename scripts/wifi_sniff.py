#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""What a Wi-Fi monitor interface hears, summed up: run in Flipper OS (root,
standard library only) by linux_check.py, sent in over the console.

    wifi_sniff.py IFACE SECONDS [ADDR KIND[,KIND...] MOST]

It reads every frame off a packet socket on IFACE, as the Wi-Fi Scanner app
does, for SECONDS (with ADDR, KIND and MOST, on past them until 3 s after
it has a frame of each KIND from ADDR, for MOST seconds at most), and prints
one line per finding, "key value...":

    listening IFACE              at once, its socket open: SECONDS from now
    frames N                     all of them
    bss BSSID SSID               each network's beacon
    sec BSSID KIND               ... its security: open, wep, wpa2, wpa2-eap,
                                 wpa3, wpa3-transition (WPA2 and WPA3: a
                                 downgrade's target)
    beacons BSSID N
    from ADDR KIND N             frames each transmitter sent, by kind
                                 (probe, auth, sae: SAE's commits and
                                 confirms, assoc, assoc-resp, disassoc,
                                 deauth, data, null, asleep, ba,
                                 protected, retry)
    to ADDR N                    data each station was sent (addr1)
    name ADDR NAME               WPS's (0x1011) or Wi-Fi Direct's device name
    kind ADDR CAT SUB            ... and its primary device type
    signal ADDR DBM              radiotap's antenna signal, the mean
    rate KIND N                  data by its PHY: legacy, ht, vht, he
    freq MHZ                     radiotap's channel
    eapol ADDR WHAT N            802.1X each transmitter sent, unprotected:
                                 start, eap-identity, eap-peap, eap-ttls,
                                 eap-mschapv2, eap-nak, eap-success,
                                 eap-failure; the 4-way handshake's m1-m4
    identity ADDR NAME           an EAP identity sent in the clear
    dhcp ADDR NAME               a station's DHCP host name, in the clear
    dns ADDR NAME                a name it looked up, in the clear
    http ADDR METHOD HOST PATH   a web request it made, in the clear
    post ADDR HOST PATH FIELDS   a form it submitted in the clear: its
                                 fields' names (an open network's portal
                                 sign-in: its password among them)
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


def security(f):
    """a beacon's network's security, from its privacy bit and its RSN
    element's AKMs (2 PSK, 8 SAE, 1 802.1X)"""
    if len(f) < 36 or not f[34] & 0x10:
        return "open"
    rsn = dict(ies(f[36:])).get(48)
    if not rsn or len(rsn) < 8:
        return "wep"
    try:
        at = 8 + 4 * struct.unpack_from("<H", rsn, 6)[0]
        akms = {rsn[at + 2 + 4 * k + 3]
                for k in range(struct.unpack_from("<H", rsn, at)[0])}
    except (struct.error, IndexError):
        return "wpa2"
    return ("wpa3-transition" if {2, 8} <= akms else "wpa3" if 8 in akms
            else "wpa2-eap" if 1 in akms else "wpa2")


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
    want = [(sys.argv[3], kind) for kind in sys.argv[4].split(",")] \
        if len(sys.argv) > 5 else []        # (none: just SECONDS)
    most = float(sys.argv[5]) if want else secs
    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3))
    s.bind((iface, 0))
    s.settimeout(0.2)
    print("listening", iface, flush=True)  # (a check may start the air now)
    frames, bss, beacons, sec = 0, {}, collections.Counter(), {}
    sent, to = collections.Counter(), collections.Counter()
    names, kinds, rates, freqs = {}, {}, collections.Counter(), set()
    signals = collections.defaultdict(list)
    eapol, idents = collections.Counter(), {}
    seen = {"dhcp": {}, "dns": set(), "http": set(), "post": set()}
    end, last = time.time() + secs, time.time() + most
    while time.time() < end or (want and time.time() < last):
        if want and all(sent[w] for w in want):
            want, end = [], max(end, time.time() + 3)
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
                sec[a2] = security(f)
                continue
            what = {4: "probe", 11: "auth", 0: "assoc", 1: "assoc-resp",
                    10: "disassoc", 12: "deauth"}.get(sub)
            if what:
                sent[a2, what] += 1
            if sub == 11 and len(f) >= 26 and f[24] == 3 and not f[25]:
                sent[a2, "sae"] += 1        # (SAE's: algorithm 3)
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
                hl = 26 if sub & 8 else 24
                if not flags & 0x40 and \
                        f[hl:hl + 8] == b"\xaa\xaa\x03\x00\x00\x00\x88\x8e":
                    eap(f[hl + 8:], a2, eapol, idents)
                elif not flags & 0x40 and flags & 1 and \
                        f[hl:hl + 8] == b"\xaa\xaa\x03\x00\x00\x00\x08\x00":
                    try:                    # a station's IPv4, in the clear
                        ipv4(f[hl + 8:], a2, seen)
                    except (IndexError, struct.error):
                        pass
    print("frames", frames)
    for b, ssid in sorted(bss.items()):
        print("bss", b, ssid)
        print("beacons", b, beacons[b])
        print("sec", b, sec.get(b, "open"))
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
    for (a, what), n in sorted(eapol.items()):
        print("eapol", a, what, n)
    for a, name in sorted(idents.items()):
        print("identity", a, name)
    for a, name in sorted(seen["dhcp"].items()):
        print("dhcp", a, name)
    for k in ("dns", "http", "post"):
        for x in sorted(seen[k]):
            print(k, *x)


def ipv4(p, a2, seen):
    """an IPv4 packet a station sent in the clear: its DHCP host name, the
    names it looks up, the web requests it makes, a form's fields' names"""
    if len(p) < 20 or p[0] >> 4 != 4:
        return
    body = p[(p[0] & 15) * 4:struct.unpack_from(">H", p, 2)[0]]
    if p[9] == 17 and len(body) >= 8:
        dport, d = struct.unpack_from(">H", body, 2)[0], body[8:]
        if dport == 67 and len(d) >= 240 and d[236:240] == b"\x63\x82\x53\x63":
            i = 240
            while i + 1 < len(d) and d[i] != 255:
                if d[i] == 12:
                    seen["dhcp"][a2] = d[i + 2:i + 2 + d[i + 1]].decode(
                        errors="replace").replace(" ", "_")
                i += 1 if d[i] == 0 else 2 + d[i + 1]
        elif dport == 53 and len(d) > 12 and not d[2] & 0x80:
            labels, i = [], 12
            while i < len(d) and 0 < d[i] < 64:
                labels.append(d[i + 1:i + 1 + d[i]].decode(errors="replace"))
                i += 1 + d[i]
            if labels:
                seen["dns"].add((a2, ".".join(labels).lower()))
    elif p[9] == 6 and len(body) >= 20 and \
            struct.unpack_from(">H", body, 2)[0] == 80:
        head, _, rest = body[(body[12] >> 4) * 4:].partition(b"\r\n\r\n")
        lines = head.decode("latin-1").split("\r\n")
        w = lines[0].split(" ")
        if len(w) == 3 and w[2].startswith("HTTP/") and \
                w[0] in ("GET", "POST", "HEAD", "PUT"):
            host = next((x.split(":", 1)[1].strip() for x in lines[1:]
                         if x.lower().startswith("host:")), "-")
            seen["http"].add((a2, w[0], host, w[1]))
            if w[0] == "POST" and b"=" in rest:
                names = [kv.split(b"=")[0].decode(errors="replace")
                         for kv in rest.split(b"&") if kv]
                seen["post"].add((a2, host, w[1].split("?")[0],
                                  ",".join(names)))


def eap(e, a2, eapol, idents):
    """an 802.1X frame (EAPOL), counted by what it is"""
    if len(e) < 4:
        return
    if e[1] == 1:
        eapol[a2, "start"] += 1
    elif e[1] == 0 and len(e) >= 8:
        code = e[4]
        n = int.from_bytes(e[6:8], "big")
        typ = e[8] if n > 4 and len(e) > 8 else None
        what = ({1: "identity", 3: "nak", 13: "tls", 21: "ttls", 25: "peap",
                 26: "mschapv2"}.get(typ, str(typ)) if typ is not None else
                {3: "success", 4: "failure"}.get(code, "?"))
        eapol[a2, "eap-" + what] += 1
        if code == 2 and typ == 1:
            idents[a2] = e[9:4 + n].decode(errors="replace")
    elif e[1] == 3 and len(e) >= 7:
        info = e[5] << 8 | e[6]
        m = (3 if info & 0x100 else 1) if info & 0x80 else \
            (4 if info & 0x200 else 2)
        eapol[a2, f"m{m}"] += 1


if __name__ == "__main__":
    main()
