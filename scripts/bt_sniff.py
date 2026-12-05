#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""What a Flipper One's Bluetooth LE scans hear, summed up: run in Flipper
OS (root, standard library only), sent in over the console, while BlueZ
scans (bluetoothctl scan on). It reads the HCI events off a raw socket on
the controller, as btmon does, for SECONDS, and prints one line per
finding, "key value...":

    reports N                    LE advertising reports, all of them
    adv ADDR PDU RSSI N          each address's: its PDU (ind, direct,
                                 scan-ind, nonconn, scan-rsp), its mean
                                 RSSI, how many reports
    kind ADDR KIND               what it is, from what it advertises: iphone
                                 (Apple's Nearby Info), airpods (Proximity
                                 Pairing), airtag (Find My), apple-action
                                 (Nearby Action: a setup pop-up), ibeacon,
                                 eddystone-uid, eddystone-url, fastpair,
                                 swiftpair, samsung (its Easy Setup: buds,
                                 watches), smarttag, tile, heartrate, named,
                                 unknown
    name ADDR NAME               its name (complete or shortened)
    mfr ADDR COMPANY HEX         its manufacturer-specific data
    svc ADDR UUID HEX            its service data (16-bit UUIDs)
    uuids ADDR UUID,...          its services (16-bit)
    ibeacon ADDR UUID MAJOR MINOR
    url ADDR URL                 an Eddystone-URL's
    addrs KIND N                 how many addresses each kind came from
                                 (a spam's many: a new one each PDU)

    bt_sniff.py SECONDS [HCI]

kind_of() is the classifier, which scripts/bt_air.py's self-test uses too.
"""
import collections
import socket
import struct
import sys
import time

APPLE, MICROSOFT, SAMSUNG = 0x004c, 0x0006, 0x0075
PDUS = {0: "ind", 1: "direct", 2: "scan-ind", 3: "nonconn", 4: "scan-rsp"}
# Eddystone-URL's schemes and expansions
SCHEMES = ("http://www.", "https://www.", "http://", "https://")
EXPAND = (".com/", ".org/", ".edu/", ".net/", ".info/", ".biz/", ".gov/",
          ".com", ".org", ".edu", ".net", ".info", ".biz", ".gov")


def ads(data):
    """advertising data's AD structures: type -> [values]"""
    out = collections.defaultdict(list)
    i = 0
    while i < len(data) and data[i]:
        n = data[i]
        if i + 1 + n > len(data):
            break
        out[data[i + 1]].append(bytes(data[i + 2:i + 1 + n]))
        i += 1 + n
    return out


def uuids16(ad):
    return {struct.unpack_from("<H", v, k)[0] for t in (2, 3)
            for v in ad.get(t, []) for k in range(0, len(v) - 1, 2)}


def svcdata(ad):
    return {struct.unpack_from("<H", v)[0]: v[2:]
            for v in ad.get(0x16, []) if len(v) >= 2}


def mfrs(ad):
    return [(struct.unpack_from("<H", v)[0], v[2:])
            for v in ad.get(0xff, []) if len(v) >= 2]


def eddystone_url(frame):
    """an Eddystone-URL frame's URL (its type 0x10, TX power, scheme...)"""
    if len(frame) < 3 or frame[2] >= len(SCHEMES):
        return None
    return SCHEMES[frame[2]] + "".join(
        EXPAND[c] if c < len(EXPAND) else chr(c) for c in frame[3:])


def kind_of(ad):
    """what an advertiser is, from its AD structures"""
    for company, d in mfrs(ad):
        if company == APPLE and d:
            t = d[0]
            if t == 0x02 and len(d) >= 23:
                return "ibeacon"
            return {0x12: "airtag", 0x07: "airpods", 0x0f: "apple-action",
                    0x10: "iphone"}.get(t, "apple")
        if company == MICROSOFT and d[:1] == b"\x03":
            return "swiftpair"
        if company == SAMSUNG:
            return "samsung"
    svc, uu = svcdata(ad), uuids16(ad)
    if 0xfe2c in svc:
        return "fastpair"
    if 0xfeaa in svc:
        return {0x00: "eddystone-uid", 0x10: "eddystone-url",
                0x20: "eddystone-tlm"}.get(svc[0xfeaa][:1][0]
                                           if svc[0xfeaa] else -1,
                                           "eddystone")
    if 0xfd5a in svc:
        return "smarttag"
    if 0xfeed in svc or {0xfeed, 0xfeec} & uu:
        return "tile"
    if 0x180d in uu:
        return "heartrate"
    if ad.get(9) or ad.get(8):
        return "named"
    return "unknown"


def main():
    secs = float(sys.argv[1])
    dev = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    s = socket.socket(getattr(socket, "AF_BLUETOOTH", 31), socket.SOCK_RAW,
                      getattr(socket, "BTPROTO_HCI", 1))
    s.setsockopt(getattr(socket, "SOL_HCI", 0),
                 getattr(socket, "HCI_FILTER", 2),
                 struct.pack("<IIIH2x", 0xffffffff, 0xffffffff, 0xffffffff,
                             0))                # (hci_ufilter: 16 octets)
    s.bind((dev,))
    s.settimeout(0.2)
    reports, seen = 0, collections.Counter()
    rssi = collections.defaultdict(list)
    pdu, data, kinds = {}, collections.defaultdict(dict), {}
    end = time.time() + secs
    while time.time() < end:
        try:
            pkt = s.recv(1024)
        except socket.timeout:
            continue
        if len(pkt) < 5 or pkt[0] != 0x04 or pkt[1] != 0x3e or pkt[3] != 2:
            continue
        p, i = pkt[3:], 2                       # (its reports, one after
        for _ in range(p[1]):                   # another)
            if i + 9 > len(p):
                break
            t, addr, n = p[i], p[i + 2:i + 8][::-1], p[i + 8]
            d, r = p[i + 9:i + 9 + n], p[i + 9 + n] if i + 9 + n < len(p) \
                else 0
            i += 10 + n
            a = ":".join(f"{b:02X}" for b in addr)
            reports += 1
            seen[a] += 1
            rssi[a].append(r - 256 if r > 127 else r)
            pdu.setdefault(a, PDUS.get(t, str(t)))
            ad = ads(d)
            for k, v in ad.items():             # (its scan response's too)
                data[a].setdefault(k, v)
            if t != 4:
                kinds[a] = kind_of(data[a])
    print("reports", reports)
    for a in sorted(seen):
        v = rssi[a]
        print("adv", a, pdu[a], round(sum(v) / len(v)), seen[a])
    for a, k in sorted(kinds.items()):
        print("kind", a, k)
        ad = data[a]
        name = (ad.get(9) or ad.get(8) or [b""])[0].decode(errors="replace")
        if name:
            print("name", a, name.replace(" ", "_"))
        for company, d in mfrs(ad):
            print("mfr", a, f"{company:04x}", d.hex() or "-")
            if company == APPLE and len(d) >= 23 and d[0] == 2:
                u = d[2:18].hex()
                print("ibeacon", a, f"{u[:8]}-{u[8:12]}-{u[12:16]}-"
                      f"{u[16:20]}-{u[20:]}", *struct.unpack(">HH", d[18:22]))
        for uuid, d in sorted(svcdata(ad).items()):
            print("svc", a, f"{uuid:04x}", d.hex() or "-")
            if uuid == 0xfeaa and d[:1] == b"\x10":
                print("url", a, eddystone_url(d))
        uu = uuids16(ad)
        if uu:
            print("uuids", a, ",".join(f"{x:04x}" for x in sorted(uu)))
    for k, n in sorted(collections.Counter(kinds.values()).items()):
        print("addrs", k, n)


if __name__ == "__main__":
    main()
