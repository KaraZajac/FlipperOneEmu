#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Meshtastic on the LoRa module, from Flipper OS: its serial API (the
module's USB serial port), standard library only.

    lora_mesh.py [--port /dev/ttyACM0] info
    lora_mesh.py region EU_868|US|...          (the radio's region: LongFast)
    lora_mesh.py send TEXT [--to !NODE] [--wait SECONDS [--answer WORDS]]
                                               (the channel's, or a node's)
    lora_mesh.py listen SECONDS                (texts and nodes heard)

The serial API: frames of 0x94 0xC3, a big-endian 16-bit length and a
protobuf (ToRadio to the module, FromRadio back); want_config gets the
module's node, its configuration and the nodes it knows, then what comes
as it comes. A line a thing, for a program to read:
    me !NODE REGION PRESET          the module's node, its radio
    node !NODE LONGNAME (SHORT)     a node it knows or hears of
    text !FROM > !TO TEXT           a text message heard
    sent ID                         a text sent (its packet's id)
    ack ID                          ... acknowledged
    nak ID ERROR                    ... refused, or not delivered (a
                                    direct message: PKI's, and the
                                    node's key not yet heard: NO_KEY)
A direct message NAKed PKI_UNKNOWN_PUBKEY (the node had not heard the
module's key, which the module then sends it) is sent again, once, as
Meshtastic's apps do. Connecting, it gives the module the time, as they do
too (with no clock of its own, the module takes what it sent before a
reboot for just sent, and holds its node info back for 10 minutes).
"""
import argparse
import os
import random
import select
import struct
import sys
import time
import tty

REGIONS = {"UNSET": 0, "US": 1, "EU_433": 2, "EU_868": 3, "CN": 4, "JP": 5,
           "ANZ": 6, "KR": 7, "TW": 8, "RU": 9, "IN": 10, "NZ_865": 11,
           "TH": 12, "LORA_24": 13, "UA_433": 14, "UA_868": 15}
PRESETS = {0: "LONG_FAST", 1: "LONG_SLOW", 3: "MEDIUM_SLOW", 4: "MEDIUM_FAST",
           5: "SHORT_SLOW", 6: "SHORT_FAST", 7: "LONG_MODERATE",
           8: "SHORT_TURBO"}
BROADCAST = 0xffffffff
# Routing's errors (Meshtastic's mesh.proto)
ERRORS = {1: "NO_ROUTE", 2: "GOT_NAK", 3: "TIMEOUT", 4: "NO_INTERFACE",
          5: "MAX_RETRANSMIT", 6: "NO_CHANNEL", 7: "TOO_LARGE",
          8: "NO_RESPONSE", 9: "DUTY_CYCLE_LIMIT", 32: "BAD_REQUEST",
          33: "NOT_AUTHORIZED", 34: "PKI_FAILED", 35: "PKI_UNKNOWN_PUBKEY",
          38: "RATE_LIMIT_EXCEEDED", 39: "NO_KEY"}
PKI_UNKNOWN_PUBKEY = 35


def varint(n):
    out = bytearray()
    while True:
        b = n & 0x7f
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def pb_int(field, n):
    return varint(field << 3) + varint(n)


def pb_bytes(field, b):
    return varint(field << 3 | 2) + varint(len(b)) + b


def pb_fixed32(field, n):
    return varint(field << 3 | 5) + struct.pack("<I", n)


def pb_parse(b):
    out, i = {}, 0
    while i < len(b):
        k, i = read_varint(b, i)
        field, wt = k >> 3, k & 7
        if wt == 0:
            v, i = read_varint(b, i)
        elif wt == 1:
            v = struct.unpack_from("<Q", b, i)[0]
            i += 8
        elif wt == 2:
            n, i = read_varint(b, i)
            v = b[i:i + n]
            i += n
        elif wt == 5:
            v = struct.unpack_from("<I", b, i)[0]
            i += 4
        else:
            raise ValueError("wire type %d" % wt)
        out.setdefault(field, []).append(v)
    return out


def read_varint(b, i):
    n = shift = 0
    while True:
        c = b[i]
        i += 1
        n |= (c & 0x7f) << shift
        shift += 7
        if not c & 0x80:
            return n, i


def first(d, field, default=None):
    return d.get(field, [default])[0]


def name(num):
    return "^all" if num == BROADCAST else "!%08x" % num


class Module:
    def __init__(self, port):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        self.buf = b""
        self.me = None
        self.heard = time.time()
        os.write(self.fd, b"\xc3" * 32)         # (wakes its API)
        time.sleep(0.3)

    def send(self, to_radio):
        os.write(self.fd, b"\x94\xc3" + struct.pack(">H", len(to_radio)) +
                 to_radio)

    def ask(self, cid, since):
        """want_config again, after 5 s of nothing"""
        if time.time() - since > 5 and time.time() - self.heard > 5:
            os.write(self.fd, b"\xc3" * 32)
            self.send(pb_int(3, cid))
            self.heard = time.time()

    def frames(self, seconds, idle=None):
        end = time.time() + seconds
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.2)
            if r:
                self.buf += os.read(self.fd, 4096)
                self.heard = time.time()
            elif idle:
                idle()
            while True:
                j = self.buf.find(b"\x94\xc3")
                if j < 0 or len(self.buf) < j + 4:
                    self.buf = self.buf[max(j, len(self.buf) - 1):] \
                        if j < 0 else self.buf[j:]
                    break
                n = self.buf[j + 2] << 8 | self.buf[j + 3]
                if n > 512:                     # (not a frame: log text)
                    self.buf = self.buf[j + 2:]
                    continue
                if len(self.buf) < j + 4 + n:
                    self.buf = self.buf[j:]
                    break
                frame = self.buf[j + 4:j + 4 + n]
                self.buf = self.buf[j + 4 + n:]
                try:
                    yield pb_parse(frame)
                except (ValueError, IndexError):
                    continue

    def config(self, seconds=60):
        """want_config: the module's node and radio, the nodes it knows (asked
        again while it says nothing: its API comes up after its USB)"""
        cid = random.getrandbits(31)
        self.send(pb_int(3, cid))
        asked = time.time()
        region, preset = 0, 0
        for f in self.frames(seconds, idle=lambda: self.ask(cid, asked)):
            if 3 in f:
                self.me = first(pb_parse(f[3][0]), 1)
            if 4 in f:
                self.node(pb_parse(f[4][0]))
            if 5 in f:
                cfg = pb_parse(f[5][0])
                if 6 in cfg:
                    lora = pb_parse(cfg[6][0])
                    region = first(lora, 7, 0)
                    preset = first(lora, 2, 0)
            if first(f, 7) == cid:
                break
        if self.me is None:
            sys.exit("no answer from the module's serial API")
        self.admin(pb_fixed32(43, int(time.time())))     # set_time_only
        regname = next((k for k, v in REGIONS.items() if v == region), region)
        print("me %s %s %s" % (name(self.me or 0), regname,
                               PRESETS.get(preset, preset)), flush=True)

    def admin(self, message, want_response=False):
        """an AdminMessage to the module's own node"""
        data = pb_int(1, 6) + pb_bytes(2, message)          # ADMIN_APP
        if want_response:
            data += pb_int(3, 1)
        self.send(pb_bytes(1, pb_fixed32(2, self.me) + pb_bytes(4, data) +
                           pb_fixed32(6, random.getrandbits(32))))

    def text(self, text, to=BROADCAST):
        """a text, wanting an ack: its packet's id"""
        pid = random.getrandbits(32)
        data = pb_int(1, 1) + pb_bytes(2, text.encode())
        self.send(pb_bytes(1, pb_fixed32(2, to) + pb_bytes(4, data) +
                           pb_fixed32(6, pid) + pb_int(10, 1)))
        print("sent %08x" % pid, flush=True)
        return pid

    def node(self, ni):
        user = pb_parse(first(ni, 2, b""))
        print("node %s %s (%s)" % (
            name(first(ni, 1, 0)),
            first(user, 2, b"").decode("utf-8", "replace") or "?",
            first(user, 3, b"").decode("utf-8", "replace")), flush=True)

    def packet(self, mp, sent=()):
        """a packet's line; a NAK's error, if one of @sent's"""
        d = pb_parse(first(mp, 4, b"")) if 4 in mp else {}
        port = first(d, 1, 0)
        if port == 1:
            self.texts.append(first(d, 2, b"").decode("utf-8", "replace"))
            print("text %s > %s %s" % (
                name(first(mp, 1, 0)), name(first(mp, 2, 0)),
                self.texts[-1]), flush=True)
        elif port == 5 and first(d, 6, 0) in sent:
            error = first(pb_parse(first(d, 2, b"")), 3, 0)
            if not error:
                self.acked = True
                print("ack %08x" % first(d, 6, 0), flush=True)
            else:
                print("nak %08x %s" % (first(d, 6, 0),
                                       ERRORS.get(error, error)), flush=True)
                return error
        elif port == 4:
            user = pb_parse(first(d, 2, b""))
            print("node %s %s (%s)" % (
                name(first(mp, 1, 0)),
                first(user, 2, b"").decode("utf-8", "replace"),
                first(user, 3, b"").decode("utf-8", "replace")), flush=True)

    def listen(self, seconds, sent=(), again=None, answer=None):
        """what comes for @seconds; @again(error) for a NAK of @sent's: true
        if it sent again; @answer: no longer than until @sent is acked and a
        text with that in it has come, or it is refused"""
        self.acked, self.texts = False, []
        for f in self.frames(seconds):
            if 2 in f:
                error = self.packet(pb_parse(f[2][0]), sent)
                if error and not (again and again(error)) and answer:
                    break
            if 4 in f:
                self.node(pb_parse(f[4][0]))
            if answer and self.acked and any(answer in t for t in self.texts):
                break


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("what", choices=["info", "region", "send", "listen"])
    ap.add_argument("arg", nargs="?")
    ap.add_argument("--to", help="a node (!xxxxxxxx); the channel unless")
    ap.add_argument("--wait", type=float, default=30,
                    help="send: seconds to listen afterwards")
    ap.add_argument("--answer", metavar="WORDS",
                    help="send: ... or until it is acknowledged and a text "
                    "with WORDS in it has come, or it is refused")
    args = ap.parse_args()
    m = Module(args.port)
    m.config()
    if args.what == "region":
        lora = (pb_int(1, 1) + pb_int(2, 0) + pb_int(7, REGIONS[args.arg]) +
                pb_int(8, 3) + pb_int(9, 1))    # use_preset, LONG_FAST, hops
        m.admin(pb_bytes(34, pb_bytes(6, lora)), True)  # set_config: lora
        print("region %s set: the module restarts" % args.arg, flush=True)
    elif args.what == "send":
        to = int(args.to.lstrip("!"), 16) if args.to else BROADCAST
        sent = [m.text(args.arg, to)]

        def again(error):                   # (once, its key now sent)
            if error == PKI_UNKNOWN_PUBKEY and len(sent) == 1:
                time.sleep(5)
                sent.append(m.text(args.arg, to))
                return True
        m.listen(args.wait, sent=sent, again=again, answer=args.answer)
    elif args.what == "listen":
        m.listen(float(args.arg or 30))
    return 0


if __name__ == "__main__":
    sys.exit(main())
