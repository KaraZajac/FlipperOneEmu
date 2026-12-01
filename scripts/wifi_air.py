#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The shared Wi-Fi air around emulated Flipper Ones' MT7921 radios: what
each puts on a channel, the others on it hear.

    scripts/wifi_air.py [-n NAME]... [--beacon-channel CH] [--beacon-ssid S]
                        [--no-beacon] [--quiet]

Connects to each device's Wi-Fi air (devices/NAME/wifi-air.sock, from
`run --wifi-air`; "one" unless told) and is the medium between them: a frame
one device transmits on a channel (its {"tx": ...} line) is relayed to every
other device as a frame heard on that channel (an {"rx": ...} line), which a
chip sniffing the channel hears. With two or more devices this is how one
Flipper's radio hears another's.

So that a single device has something to hear, the medium also beacons a
test network of its own on a channel (--beacon-channel, 6 by default;
--beacon-ssid, POMEGRANATE-TEST; --no-beacon to be the bare relay). Put the
chip in monitor mode on that channel and it hears the beacon.

Each frame is logged by what it is (a beacon, a probe, a deauthentication,
data), with its SSID where it has one. --quiet logs nothing.

This is scaffolding for POMEGRANATE (github.com/KaraZajac/POMEGRANATE): the
first step of giving the emulator a real shared air. Standard library only.
"""
import argparse
import json
import os
import pathlib
import selectors
import socket
import struct
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent

BROADCAST = b"\xff\xff\xff\xff\xff\xff"
TEST_BSSID = b"\x02\x00\x00\x50\x4f\x4d"        # locally administered, "POM"


def beacon(bssid, ssid, channel, seq):
    """an 802.11 beacon frame: an open network @ssid on @channel"""
    ssid_b = ssid.encode()[:32]
    hdr = struct.pack("<H", 0x0080)             # beacon (mgmt, subtype 8)
    hdr += b"\x00\x00" + BROADCAST + bssid + bssid
    hdr += struct.pack("<H", (seq & 0xfff) << 4)
    body = struct.pack("<Q", int(time.time() * 1_000_000))  # timestamp
    body += struct.pack("<H", 100)              # beacon interval (TU)
    body += struct.pack("<H", 0x0001)           # capability: ESS
    body += bytes([0, len(ssid_b)]) + ssid_b    # SSID element
    body += bytes([1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x18, 0x30, 0x48])
    body += bytes([3, 1, channel])              # DS parameter set
    return hdr + body


def describe(frame):
    """a short human label for an 802.11 frame, with its SSID if any"""
    if len(frame) < 10:
        return "runt"
    fc = frame[0]
    ftype, sub = (fc >> 2) & 3, (fc >> 4) & 0xf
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
    i = 0
    while i + 2 <= len(ies):
        eid, ln = ies[i], ies[i + 1]
        if eid == 0:
            return "<" + ies[i + 2:i + 2 + ln].decode("ascii", "replace") \
                + ">"
        i += 2 + ln
    return None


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
    ap.add_argument("--no-beacon", action="store_true",
                    help="be the bare relay, no test network")
    ap.add_argument("--quiet", action="store_true", help="log nothing")
    args = ap.parse_args()
    names = args.names or ["one"]

    sel = selectors.DefaultSelector()
    socks = {}                                  # name -> socket
    bufs = {}                                   # name -> bytes
    for name in names:
        s = connect(name)
        socks[name] = s
        bufs[name] = b""
        sel.register(s, selectors.EVENT_READ, name)
    if not args.quiet:
        print(f"wifi_air: the medium for {', '.join(names)}"
              + ("" if args.no_beacon else
                 f"; beaconing <{args.beacon_ssid}> on channel "
                 f"{args.beacon_channel}"), flush=True)

    def log(src, inner):
        if args.quiet:
            return
        hexpl = inner.get("payload", "")
        try:
            frame = bytes.fromhex(hexpl)
        except ValueError:
            frame = b""
        print(f"  {src:>8} ch{inner.get('ch', '?'):<3} "
              f"{inner.get('dbm', '?')} dBm  {describe(frame)}", flush=True)

    def relay(src, inner):
        """a frame from @src: every other device on its channel hears it"""
        line = (json.dumps({"rx": inner}) + "\n").encode()
        for name, s in socks.items():
            if name != src:
                try:
                    s.sendall(line)
                except OSError:
                    pass

    def inject(inner):
        """the medium's own frame to every device (the test beacon)"""
        line = (json.dumps({"rx": inner}) + "\n").encode()
        for s in socks.values():
            try:
                s.sendall(line)
            except OSError:
                pass

    seq = [0]
    next_beacon = 0.0

    def send_beacon():
        seq[0] = (seq[0] + 1) & 0xfff
        f = beacon(TEST_BSSID, args.beacon_ssid, args.beacon_channel, seq[0])
        inject({"ch": args.beacon_channel, "band":
                2 if args.beacon_channel > 14 else 1, "dbm": -48,
                "payload": f.hex()})

    while True:
        timeout = None
        if not args.no_beacon:
            timeout = max(0.0, next_beacon - time.monotonic())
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
                if isinstance(inner, dict):
                    log(name, inner)
                    relay(name, inner)
        if not args.no_beacon and time.monotonic() >= next_beacon:
            send_beacon()
            next_beacon = time.monotonic() + 0.1


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
