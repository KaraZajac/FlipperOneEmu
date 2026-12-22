#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The air around emulated Flipper Ones' LoRa modules: what each sends, the
others hear, and a Meshtastic mesh of its own around them.

    scripts/lora_air.py [-n NAME]... [--quiet] [--no-mesh]

Connects to each device's LoRa module (devices/NAME/lora-air.sock, `run
--lora`; "one" unless told) and relays every packet one sends to the others
(the SX1262 model hears it if it is listening on that frequency, spreading
factor, bandwidth, sync word and IQ polarity), printing what it was: for
Meshtastic's packets on the default channel (LongFast's key), who sent it
to whom, and what (a text, a node's info, a position, telemetry, an ack).

A small mesh is on the air too, Meshtastic nodes that the modules hear on
the channel the first of them is on (EU_868's LongFast until one sends):
- "Emulator Bot" (!e7e70001): its node info and its position (at the
  Royal Observatory, Greenwich) now and then, and its node info to a node
  it hears for the first time (asking for that one's); it answers a text to
  the channel, or to itself, with one of its own, and acks one to itself
  (or NAKs it, PKI_UNKNOWN_PUBKEY, if it has not heard the sender's key: the
  sender then sends its node info, and its client sends again);
- "Emulator Repeater" (!e7e70002): its node info; it rebroadcasts what a
  module floods to the channel, as a repeater does (the sender's implicit
  ack), and again when the sender sends it again (its hop limit still its
  hop start: the implicit ack lost), as Meshtastic's FloodingRouter does.
Direct messages are Meshtastic's PKI, as its firmware since 2.5 sends them
to a node whose key it has (and since 2.7 only so): X25519 between the two
nodes' keys, AES-256-CCM. The mesh's nodes have keys of their own, and learn
a module's from its node info. `--no-mesh`: the relay alone. Standard
library only (AES, CCM and X25519 are here).
"""
import argparse
import hashlib
import json
import pathlib
import random
import socket
import struct
import sys
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
BROADCAST = 0xffffffff
# Meshtastic's default channel key ("AQ=="), and LongFast's name
DEFAULT_KEY = bytes.fromhex("d4f1bb3a20290759f0bcffabcf4e6901")
CHANNEL = b"LongFast"
# EU_868's LongFast, until a module shows what it uses
DEFAULT_RADIO = {"freq": 869525000, "sf": 11, "bw": 250000, "cr": 5,
                 "sync": 0x24b4, "iq": False, "crc": True, "preamble": 16,
                 "implicit": False}
# an ack's wait after the packet's end: the module's own turnaround, to
# receive again after it sent, is slower emulated than on the chip
ACK_S = 1.0
PORTS = {1: "text", 3: "position", 4: "nodeinfo", 5: "routing", 6: "admin",
         67: "telemetry", 70: "traceroute", 71: "neighborinfo"}

# --------------------------------------------------------------- AES-128

SBOX = bytes.fromhex(
    "637c777bf26b6fc53001672bfed7ab76ca82c97dfa5947f0add4a2af9ca472c0"
    "b7fd9326363ff7cc34a5e5f171d8311504c723c31896059a071280e2eb27b275"
    "09832c1a1b6e5aa0523bd6b329e32f8453d100ed20fcb15b6acbbe394a4c58cf"
    "d0efaafb434d338545f9027f503c9fa851a3408f929d38f5bcb6da2110fff3d2"
    "cd0c13ec5f974417c4a77e3d645d197360814fdc222a908846eeb814de5e0bdb"
    "e0323a0a4906245cc2d3ac629195e479e7c8376d8dd54ea96c56f4ea657aae08"
    "ba78252e1ca6b4c6e8dd741f4bbd8b8a703eb5664803f60e613557b986c11d9e"
    "e1f8981169d98e949b1e87e9ce5528df8ca1890dbfe6426841992d0fb054bb16")


def xtime(a):
    return ((a << 1) ^ 0x1b) & 0xff if a & 0x80 else a << 1


def aes_keys(key):
    """the round keys of AES-128 or AES-256"""
    nk = len(key) // 4
    rounds = nk + 6
    w = [list(key[i:i + 4]) for i in range(0, len(key), 4)]
    rcon = 1
    for i in range(nk, 4 * (rounds + 1)):
        t = list(w[i - 1])
        if i % nk == 0:
            t = [SBOX[b] for b in t[1:] + t[:1]]
            t[0] ^= rcon
            rcon = xtime(rcon)
        elif nk > 6 and i % nk == 4:
            t = [SBOX[b] for b in t]
        w.append([a ^ b for a, b in zip(w[i - nk], t)])
    return [sum(w[r * 4:r * 4 + 4], []) for r in range(rounds + 1)]


def aes_block(keys, block):
    rounds = len(keys) - 1
    s = [a ^ b for a, b in zip(block, keys[0])]
    for r in range(1, rounds + 1):
        s = [SBOX[b] for b in s]
        s = [s[(i + 4 * (i % 4)) % 16] for i in range(16)]      # ShiftRows
        if r < rounds:
            m = []
            for c in range(4):
                a = s[4 * c:4 * c + 4]
                t = a[0] ^ a[1] ^ a[2] ^ a[3]
                m += [a[i] ^ t ^ xtime(a[i] ^ a[(i + 1) % 4]) for i in range(4)]
            s = m
        s = [a ^ b for a, b in zip(s, keys[r])]
    return bytes(s)


def aes_ctr(key, nonce, data):
    """Meshtastic's AES-CTR: the counter the IV's last 4 bytes, big-endian"""
    keys, out = aes_keys(key), bytearray()
    for i in range(0, len(data), 16):
        ks = aes_block(keys, nonce[:12] + struct.pack(">I", i // 16))
        out += bytes(a ^ b for a, b in zip(data[i:i + 16], ks))
    return bytes(out)


def ccm(key, nonce, data, tag=None, aad=b"", m=8):
    """AES-CCM (RFC 3610) with a 13-byte nonce (L = 2), as Meshtastic's PKI
    has it (hostap's aes_ccm_ae, M = 8): encrypting (tag None), the
    ciphertext and its tag; decrypting, the plaintext, or None if the tag
    is wrong"""
    keys = aes_keys(key)
    ctr = [aes_block(keys, bytes([1]) + nonce + struct.pack(">H", i))
           for i in range((len(data) + 15) // 16 + 1)]
    stream = b"".join(ctr[1:])
    out = bytes(a ^ b for a, b in zip(data, stream))
    plain = data if tag is None else out
    x = aes_block(keys, bytes([(0x40 if aad else 0) | (m - 2) // 2 << 3 | 1]) +
                  nonce + struct.pack(">H", len(plain)))
    a = (struct.pack(">H", len(aad)) + aad) if aad else b""
    for blob in (a, plain):
        blob += b"\0" * (-len(blob) % 16)
        for i in range(0, len(blob), 16):
            x = aes_block(keys, bytes(p ^ q for p, q in zip(x, blob[i:i + 16])))
    mac = bytes(p ^ q for p, q in zip(x[:m], ctr[0]))
    if tag is None:
        return out, mac
    return out if mac == tag else None


P25519 = 2 ** 255 - 19


def x25519(k, u=b"\x09" + b"\0" * 31):
    """X25519 (RFC 7748): @k times the point @u (the base point unless told)"""
    k = bytearray(k)
    k[0] &= 248
    k[31] = k[31] & 127 | 64
    k = int.from_bytes(k, "little")
    x1 = int.from_bytes(u, "little") & ((1 << 255) - 1)
    x2, z2, x3, z3, swap = 1, 0, x1, 1, 0
    for t in reversed(range(255)):
        bit = k >> t & 1
        if swap ^ bit:
            x2, x3, z2, z3 = x3, x2, z3, z2
        swap = bit
        a, b = (x2 + z2) % P25519, (x2 - z2) % P25519
        aa, bb = a * a % P25519, b * b % P25519
        e = (aa - bb) % P25519
        c, d = (x3 + z3) % P25519, (x3 - z3) % P25519
        da, cb = d * a % P25519, c * b % P25519
        x3, z3 = (da + cb) ** 2 % P25519, x1 * (da - cb) ** 2 % P25519
        x2, z2 = aa * bb % P25519, e * (aa + 121665 * e) % P25519
    if swap:
        x2, z2 = x3, z3
    return (x2 * pow(z2, P25519 - 2, P25519) % P25519).to_bytes(32, "little")


# ------------------------------------------------------------ protobufs

def varint(n):
    out = bytearray()
    while True:
        b = n & 0x7f
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def pb_int(field, n):
    return varint(field << 3) + varint(n & 0xffffffffffffffff)


def pb_bytes(field, b):
    return varint(field << 3 | 2) + varint(len(b)) + b


def pb_fixed32(field, n):
    return varint(field << 3 | 5) + struct.pack("<I", n & 0xffffffff)


def pb_parse(b):
    """{field: [values]}: ints for varints and fixed32s, bytes otherwise"""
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


# ------------------------------------------------------ Meshtastic's packets

def channel_hash(name=CHANNEL, key=DEFAULT_KEY):
    h = 0
    for c in name + key:
        h ^= c
    return h


def nonce(sender, pid):
    return struct.pack("<QI", pid, sender) + b"\0" * 4


def pki_nonce(sender, pid, extra):
    """PKI's nonce (CryptoEngine::initNonce): the packet's id, the extra
    nonce over the id's high half, the sender; CCM's 13 bytes of it"""
    return struct.pack("<III", pid, extra, sender) + b"\0"


def mesh_build(to, sender, pid, data, hop_limit=3, hop_start=3,
               want_ack=False, relay=None, pki=None):
    """a packet on the channel (LongFast's key), or with @pki (the two
    nodes' shared key) a direct message as PKI makes it: its channel byte
    0, then the ciphertext, CCM's tag and the extra nonce"""
    flags = hop_limit & 7 | (8 if want_ack else 0) | (hop_start & 7) << 5
    hdr = struct.pack("<IIIBBBB", to, sender, pid, flags,
                      0 if pki else channel_hash(), 0,
                      (sender if relay is None else relay) & 0xff)
    if pki:
        extra = random.getrandbits(32) | 1
        body, tag = ccm(pki, pki_nonce(sender, pid, extra), data)
        return hdr + body + tag + struct.pack("<I", extra)
    return hdr + aes_ctr(DEFAULT_KEY, nonce(sender, pid), data)


def mesh_parse(payload, pki=None):
    """the header's fields and the decrypted Data (its "data"), or None; a
    direct message's PKI too if @pki(sender, to) gives their shared key"""
    if len(payload) < 16:
        return None
    to, sender, pid, flags, ch, nh, relay = struct.unpack_from("<IIIBBBB",
                                                              payload)
    p = {"to": to, "from": sender, "id": pid, "hop_limit": flags & 7,
         "want_ack": bool(flags & 8), "hop_start": flags >> 5 & 7,
         "channel": ch, "relay": relay, "raw": payload}
    key = pki(sender, to) if pki and ch == 0 and len(payload) > 28 else None
    if key:
        extra = struct.unpack_from("<I", payload, len(payload) - 4)[0]
        plain = ccm(key, pki_nonce(sender, pid, extra), payload[16:-12],
                    tag=payload[-12:-4])
        try:
            if plain is not None:
                p["data"], p["pki"] = pb_parse(plain), True
        except (ValueError, IndexError):
            pass
        return p
    if ch != channel_hash():
        return p
    try:
        p["data"] = pb_parse(aes_ctr(DEFAULT_KEY, nonce(sender, pid),
                                     payload[16:]))
    except (ValueError, IndexError):
        pass
    return p


def node_name(num):
    return "^all" if num == BROADCAST else "!%08x" % num


def describe(p):
    if p is None:
        return "(not Meshtastic's)"
    head = "%s > %s id %08x hop %d/%d%s%s" % (
        node_name(p["from"]), node_name(p["to"]), p["id"], p["hop_limit"],
        p["hop_start"], " want-ack" if p["want_ack"] else "",
        " PKI" if p.get("pki") else "")
    d = p.get("data")
    if d is None:
        return head + " (another channel, or a direct message's PKI)"
    port = first(d, 1, 0)
    payload = first(d, 2, b"")
    what = PORTS.get(port, "port %d" % port)
    if port == 1:
        what += " %r" % payload.decode("utf-8", "replace")
    elif port == 4:
        u = pb_parse(payload)
        what += " %r (%s)" % (first(u, 2, b"").decode("utf-8", "replace"),
                              first(u, 3, b"").decode("utf-8", "replace"))
    elif port == 3:
        q = pb_parse(payload)
        lat = struct.unpack("<i", struct.pack("<I", first(q, 1, 0)))[0]
        lon = struct.unpack("<i", struct.pack("<I", first(q, 2, 0)))[0]
        what += " %.5f,%.5f" % (lat / 1e7, lon / 1e7)
    elif port == 5:
        what += " for %08x" % first(d, 6, 0)
    return head + ": " + what


# -------------------------------------------------------------- the air

class Device:
    """a module's air socket: its lines in, packets out"""

    def __init__(self, name):
        self.name = name
        self.path = ROOT / "devices" / name / "lora-air.sock"
        self.sock = None
        self.lock = threading.Lock()

    def send(self, rx):
        with self.lock:
            if self.sock:
                try:
                    self.sock.sendall((json.dumps({"rx": rx}) + "\n").encode())
                except OSError:
                    self.sock = None


class Air:
    def __init__(self, names, mesh, quiet):
        self.devices = [Device(n) for n in names]
        self.mesh = mesh
        self.quiet = quiet
        self.radio = dict(DEFAULT_RADIO)
        self.lock = threading.Lock()
        self.bot = {"num": 0xe7e70001, "long": "Emulator Bot",
                    "short": "EBOT", "lat": 51.47794, "lon": -0.00146}
        self.repeater = {"num": 0xe7e70002, "long": "Emulator Repeater",
                         "short": "ERPT"}
        for node in (self.bot, self.repeater):  # (their keys: the same always)
            node["priv"] = hashlib.sha256(b"FlipperOneEmu " +
                                          node["long"].encode()).digest()
            node["pub"] = x25519(node["priv"])
        self.keys = {}                  # a module's node: its public key
        self.seen = set()
        self.flooding = set()           # (the repeater's floods on their way)
        self.greeted = set()
        self.air_free = 0.0             # (the channel busy until then)

    def say(self, line):
        if not self.quiet:
            print(time.strftime("%H:%M:%S"), line, flush=True)

    def deliver(self, payload, from_dev=None, rssi=-72, snr=9.0):
        rx = dict(self.radio, payload=payload.hex(), rssi=rssi, snr=snr)
        for dev in self.devices:
            if dev is not from_dev:
                dev.send(rx)

    def shared(self, ours, theirs):
        """the PKI key of one of the mesh's nodes (@ours) and a module's
        node whose key it has heard (AES-256's: SHA-256 of X25519's)"""
        node = next((n for n in (self.bot, self.repeater)
                     if n["num"] == ours), None)
        if node is None or theirs not in self.keys:
            return None
        return hashlib.sha256(x25519(node["priv"], self.keys[theirs])).digest()

    def send(self, pkt, label="mesh TX", key=None):
        """a packet of the mesh's on the air, once it is free: a node looks
        for activity on the channel before it sends (two packets at once
        collide: a radio hears the first, and one that sends hears none)"""
        while True:
            with self.lock:
                wait = self.air_free - time.monotonic()
                if wait <= 0:
                    self.air_free = (time.monotonic() +
                                     self.airtime(len(pkt)) + 0.3)
                    break
            time.sleep(wait)
        self.say("%s %s" % (label, describe(mesh_parse(pkt,
                                                       lambda s, t: key))))
        self.deliver(pkt)

    def transmit(self, to, data, want_ack=False, sender=None, pki=False):
        """a packet of one of the mesh's nodes (the bot's unless told); a
        direct message with @pki is PKI's, if the node's key is known"""
        node = sender or self.bot
        key = self.shared(node["num"], to) if pki else None
        self.send(mesh_build(to, node["num"], random.getrandbits(32), data,
                             want_ack=want_ack, pki=key), key=key)

    def ack(self, to, pid, error=0):
        """the bot's ack of a packet to it (Routing: no error), or its NAK
        (an error); on the channel's key, as Meshtastic's are"""
        self.transmit(to, pb_int(1, 5) + pb_bytes(2, pb_int(3, error)) +
                      pb_fixed32(6, pid))

    def node_info(self, node, to=BROADCAST, want_response=False):
        user = (pb_bytes(1, node_name(node["num"]).encode()) +
                pb_bytes(2, node["long"].encode()) +
                pb_bytes(3, node["short"].encode()) + pb_int(5, 0) +
                pb_bytes(8, node["pub"]))
        data = pb_int(1, 4) + pb_bytes(2, user)
        if want_response:
            data += pb_int(3, 1)
        self.transmit(to, data, sender=node)

    def position(self, node):
        pos = (pb_fixed32(1, int(node["lat"] * 1e7)) +
               pb_fixed32(2, int(node["lon"] * 1e7)) + pb_int(3, 46) +
               pb_fixed32(4, int(time.time())))
        self.transmit(BROADCAST, pb_int(1, 3) + pb_bytes(2, pos), sender=node)

    def heard(self, dev, tx):
        """a module's transmission: to the others, and the mesh's answer"""
        payload = bytes.fromhex(tx.get("payload", ""))
        p = mesh_parse(payload, lambda sender, to: self.shared(to, sender))
        if p and p.get("data") and first(p["data"], 1, 0) == 4:
            try:                            # (a node's info: its key)
                key = first(pb_parse(first(p["data"], 2, b"")), 8, b"")
                if len(key) == 32:
                    self.keys[p["from"]] = key
            except (ValueError, IndexError):
                pass
        self.say("%s TX %.3f MHz SF%s %d kHz: %s" % (
            dev.name, tx.get("freq", 0) / 1e6, tx.get("sf"),
            tx.get("bw", 0) // 1000, describe(p)))
        with self.lock:
            for k in DEFAULT_RADIO:
                if k in tx:
                    self.radio[k] = tx[k]
            self.air_free = max(self.air_free, time.monotonic() +
                                self.airtime(len(payload)) + 0.3)
        self.deliver(payload, from_dev=dev, rssi=-65, snr=10.0)
        if self.mesh and p:
            threading.Thread(target=self.answer, args=(p,), daemon=True).start()

    def answer(self, p):
        """the mesh's answer to a module's packet, after its time on air (a
        sender cannot hear while it sends)"""
        sender, to = p["from"], p["to"]
        if sender in (self.bot["num"], self.repeater["num"]):
            return                          # (the mesh's own, relayed)
        wait = self.airtime(len(p["raw"]))
        if "data" not in p:
            # a direct message to the bot that it cannot open, the sender's
            # key not heard yet: a NAK, as a node's ReliableRouter sends
            # it, on which the sender sends its node info (its key)
            if to == self.bot["num"] and p["want_ack"] and \
                    p["channel"] == 0 and sender not in self.keys:
                time.sleep(wait + ACK_S)
                self.ack(sender, p["id"], error=35)    # PKI_UNKNOWN_PUBKEY
            return
        d = p["data"]
        port = first(d, 1, 0)
        floods = to == BROADCAST and p["hop_limit"] > 0 and port != 6
        if (sender, p["id"]) in self.seen:
            # a packet once heard; sent again to the bot, wanting an ack,
            # the sender did not hear ours: the ack again, as a node does
            if to == self.bot["num"] and p["want_ack"]:
                time.sleep(wait + ACK_S)
                self.ack(sender, p["id"])
            # ... sent again by its sender (its hop limit still its hop
            # start), which did not hear the flood: flooded again
            if floods and p["hop_start"] and \
                    p["hop_limit"] == p["hop_start"]:
                self.flood(p, wait)
            return
        self.seen.add((sender, p["id"]))
        if to == self.bot["num"] and p["want_ack"]:     # (its ack first)
            time.sleep(wait + ACK_S)
            self.ack(sender, p["id"])
        if floods:
            self.flood(p, wait)
        if sender not in self.greeted or (port == 4 and first(d, 3, 0)):
            # a node heard for the first time, or one asking for ours: the
            # bot's info to it, asking for its own while its key is unknown
            self.greeted.add(sender)
            time.sleep(wait + 0.8)
            self.node_info(self.bot, to=sender,
                           want_response=sender not in self.keys)
        if port == 1 and to in (BROADCAST, self.bot["num"]):
            text = first(d, 2, b"").decode("utf-8", "replace")
            time.sleep(wait + 2.0)
            reply = "Emulator Bot heard: " + text
            self.transmit(sender if to == self.bot["num"] else BROADCAST,
                          pb_int(1, 1) + pb_bytes(2, reply.encode()),
                          pki=to == self.bot["num"])

    def flood(self, p, wait):
        """the repeater's flood of a module's packet, after its time on air
        and a backoff; one at a time a packet, as a node's queue holds it"""
        key = (p["from"], p["id"])
        with self.lock:
            if key in self.flooding:
                return
            self.flooding.add(key)
        try:
            time.sleep(wait + random.uniform(0.6, 1.2))
            raw = bytearray(p["raw"])
            raw[12] = (p["hop_limit"] - 1) | (8 if p["want_ack"] else 0) | \
                p["hop_start"] << 5
            raw[15] = self.repeater["num"] & 0xff
            self.send(bytes(raw), "mesh TX (repeater)")
        finally:
            with self.lock:
                self.flooding.discard(key)

    def airtime(self, n):
        """a LoRa packet's time on air, s (Semtech's formula)"""
        r = self.radio
        sf, bw = r["sf"], r["bw"]
        de = 1 if sf >= 11 and bw <= 125000 else 0
        ts = (1 << sf) / bw
        x = 8 * n - 4 * sf + 28 + 16 * r["crc"] - 20 * r["implicit"]
        sym = 8 + max(-(-x // (4 * (sf - 2 * de))) * r["cr"], 0)
        return (r["preamble"] + 4.25 + sym) * ts

    def announce(self):
        while True:
            for node in (self.bot, self.repeater):
                self.node_info(node)
                time.sleep(2)
            self.position(self.bot)
            time.sleep(120)

    def run_device(self, dev):
        buf = b""
        while True:
            if dev.sock is None:
                try:
                    s = socket.socket(socket.AF_UNIX)
                    s.connect(str(dev.path))
                    with dev.lock:
                        dev.sock = s
                    self.say("%s: on the air" % dev.name)
                except OSError:
                    time.sleep(1)
                    continue
            try:
                chunk = dev.sock.recv(65536)
            except OSError:
                chunk = b""
            if not chunk:
                with dev.lock:
                    dev.sock = None
                self.say("%s: gone" % dev.name)
                time.sleep(1)
                continue
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                if "tx" in msg:
                    self.heard(dev, msg["tx"])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-n", "--name", action="append",
                    help="a device (devices/NAME); several, a mesh of them")
    ap.add_argument("--no-mesh", action="store_true",
                    help="no simulated nodes: the devices' relay alone")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()
    air = Air(args.name or ["one"], not args.no_mesh, args.quiet)
    for dev in air.devices:
        threading.Thread(target=air.run_device, args=(dev,),
                         daemon=True).start()
    if air.mesh:
        threading.Thread(target=air.announce, daemon=True).start()
    try:
        while True:
            time.sleep(3600)
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    sys.exit(main())
