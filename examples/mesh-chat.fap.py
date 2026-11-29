#!/usr/bin/env python3
# /// flipctl
# name = "Mesh Chat"
# icon = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAA4AAAAOCAYAAAAfSC3RAAAAKElEQVR42mNgGHrgP5EAQxMpFlBXIyE29W0kSSPZoYqumay4HLwpDQCPFo9xolJbiAAAAABJRU5ErkJggg=="
# ///
"""The LoRa module's mesh on the panel: an example of an app against a module.

It speaks Meshtastic's serial API to the module on its USB serial port (ttyACM0), as
Meshtastic's own apps do over USB, with the standard library alone: frames of 0x94
0xC3, a length and a protobuf. In FlipperOneEmu the module is `run --lora`'s, an
RP2350 with an SX1262 as the LoRa module is built, running Meshtastic's firmware for
the Pico 2. On the device it is the module with the firmware Flipper gives it, which
Flipper has not published: this app is for it as long as that speaks Meshtastic's
serial API.

The page is the channel: its texts as they come, the module's own marked "..." until
the mesh has them (an ack). Send picks a message for the channel, Nodes lists the
nodes the module knows, Region sets the radio's region (a new node has none, and is
silent until it has one; the module restarts to take it), Close leaves.

    ./flipperoneemu run --linux --net --lora
    scripts/lora_air.py                  # the air, and a mesh to talk to
    ./flipperoneemu app install examples/mesh-chat.fap.py --open
"""

import asyncio
import os
import random
import struct
import time
import tty

import flipctl

PORT = "/dev/ttyACM0"
BROADCAST = 0xFFFFFFFF
SAYINGS = ["Hello from the Flipper One", "Anyone on the mesh?", "On my way",
           "OK", "Thanks!"]
REGIONS = {1: "US", 2: "EU_433", 3: "EU_868", 4: "CN", 5: "JP", 6: "ANZ",
           7: "KR", 8: "TW", 9: "RU", 10: "IN", 11: "NZ_865", 12: "TH",
           13: "LORA_24", 14: "UA_433", 15: "UA_868"}
PRESETS = {0: "LongFast", 1: "LongSlow", 3: "MediumSlow", 4: "MediumFast",
           5: "ShortSlow", 6: "ShortFast", 7: "LongMod", 8: "ShortTurbo"}


# Protobuf, as much as the serial API needs; the field numbers are those of
# Meshtastic's protobufs (ToRadio, FromRadio, MeshPacket, Data, NodeInfo, User).

def varint(n):
    out = bytearray()
    while True:
        out.append(n & 0x7F | (0x80 if n > 0x7F else 0))
        n >>= 7
        if not n:
            return bytes(out)


def pb_int(field, n):
    return varint(field << 3) + varint(n)


def pb_bytes(field, b):
    return varint(field << 3 | 2) + varint(len(b)) + b


def pb_fixed32(field, n):
    return varint(field << 3 | 5) + struct.pack("<I", n)


def read_varint(b, i):
    n = shift = 0
    while True:
        c = b[i]
        n |= (c & 0x7F) << shift
        shift += 7
        i += 1
        if not c & 0x80:
            return n, i


def pb_parse(b):
    """{field: [values]}: ints for varints and fixed32s, bytes otherwise"""
    out, i = {}, 0
    while i < len(b):
        key, i = read_varint(b, i)
        wire = key & 7
        if wire == 0:
            v, i = read_varint(b, i)
        elif wire == 1:
            v, i = struct.unpack_from("<Q", b, i)[0], i + 8
        elif wire == 2:
            n, i = read_varint(b, i)
            v, i = b[i:i + n], i + n
        elif wire == 5:
            v, i = struct.unpack_from("<I", b, i)[0], i + 4
        else:
            raise ValueError(wire)
        out.setdefault(key >> 3, []).append(v)
    return out


def first(d, field, default=None):
    return d.get(field, [default])[0]


def utf8(b):
    return b.decode("utf-8", "replace")


class Mesh:
    """The module over its serial API: the channel's texts, and its nodes"""

    def __init__(self):
        self.fd = None
        self.me = None
        self.region = self.preset = None
        self.nodes = {}             # num: [long name, short name, last heard]
        self.said = []              # [from, to, text, packet id, acked]
        self.status = "Looking for the LoRa module..."
        self.restarting = False
        self.buf = b""
        self.changed = lambda: None

    def name(self, num):
        if num == self.me:
            return "Me"
        node = self.nodes.get(num)
        return (node[1] or node[0]) if node else "!%08x" % num

    def write(self, to_radio):
        try:
            os.write(self.fd, b"\x94\xc3" + struct.pack(">H", len(to_radio)) +
                     to_radio)
        except OSError:
            self.close("The LoRa module is gone")

    def say(self, text):
        """a text to the channel, the module to want the mesh's ack"""
        if self.fd is None or self.me is None:
            return
        pid = random.getrandbits(32)
        data = pb_int(1, 1) + pb_bytes(2, text.encode())    # TEXT_MESSAGE_APP
        self.write(pb_bytes(1, pb_fixed32(2, BROADCAST) + pb_bytes(4, data) +
                            pb_fixed32(6, pid) + pb_int(10, 1)))
        self.said.append([self.me, BROADCAST, text, pid, False])

    def set_region(self, code):
        """the radio's region, LongFast's preset with it: an AdminMessage's
        set_config to the module's own node, which restarts to take it"""
        if self.fd is None or self.me is None or REGIONS[code] == self.region:
            return
        lora = (pb_int(1, 1) + pb_int(2, 0) + pb_int(7, code) +  # use_preset,
                pb_int(8, 3) + pb_int(9, 1))        # LONG_FAST, hops, TX on
        self.admin(pb_bytes(34, pb_bytes(6, lora)), True)   # set_config: lora
        self.restarting = time.monotonic()
        self.status = "The module restarts with its region..."

    def admin(self, message, want_response=False):
        """an AdminMessage to the module's own node"""
        data = pb_int(1, 6) + pb_bytes(2, message)          # ADMIN_APP
        if want_response:
            data += pb_int(3, 1)
        self.write(pb_bytes(1, pb_fixed32(2, self.me) + pb_bytes(4, data) +
                            pb_fixed32(6, random.getrandbits(32))))

    def heard(self, f):
        """a FromRadio"""
        if 3 in f:                                  # my_info: its node
            self.me = first(pb_parse(f[3][0]), 1)
            self.restarting = False
            # its clock, as Meshtastic's apps give it: it has none of its own
            self.admin(pb_fixed32(43, int(time.time())))    # set_time_only
        if 4 in f:                                  # node_info
            ni = pb_parse(f[4][0])
            user = pb_parse(first(ni, 2, b""))
            self.nodes[first(ni, 1, 0)] = [utf8(first(user, 2, b"")),
                                           utf8(first(user, 3, b"")),
                                           first(ni, 5, 0)]
        if 5 in f:                                  # config: its LoRa's
            cfg = pb_parse(f[5][0])
            if 6 in cfg:
                lora = pb_parse(cfg[6][0])
                self.region = REGIONS.get(first(lora, 7, 0))
                self.preset = PRESETS.get(first(lora, 2, 0), "?")
        if 2 in f:                                  # packet
            self.packet(pb_parse(f[2][0]))

    def packet(self, mp):
        d = pb_parse(first(mp, 4, b""))
        port, sender = first(d, 1, 0), first(mp, 1, 0)
        if port == 1:                               # a text
            self.said.append([sender, first(mp, 2, BROADCAST),
                              utf8(first(d, 2, b"")), None, False])
        elif port == 5:                             # routing: an ack?
            routing = pb_parse(first(d, 2, b""))
            for s in self.said:
                if s[3] == first(d, 6, 0) and not first(routing, 3, 0):
                    s[4] = True
        elif port == 4:                             # a node's info
            user = pb_parse(first(d, 2, b""))
            self.nodes[sender] = [utf8(first(user, 2, b"")),
                                  utf8(first(user, 3, b"")), 0]
        if sender in self.nodes:
            self.nodes[sender][2] = int(time.time())

    def readable(self):
        try:
            chunk = os.read(self.fd, 4096)
        except BlockingIOError:
            return
        except OSError:
            chunk = b""
        if not chunk:                               # (unplugged, rebooting)
            self.close("The LoRa module is gone")
            return
        self.buf += chunk
        while True:
            i = self.buf.find(b"\x94\xc3")
            if i < 0 or len(self.buf) < i + 4:
                self.buf = self.buf[i:] if i >= 0 else self.buf[-1:]
                break
            n = self.buf[i + 2] << 8 | self.buf[i + 3]
            if n > 512:                             # (its log's text, not ours)
                self.buf = self.buf[i + 2:]
                continue
            if len(self.buf) < i + 4 + n:
                self.buf = self.buf[i:]
                break
            frame, self.buf = self.buf[i + 4:i + 4 + n], self.buf[i + 4 + n:]
            try:
                self.heard(pb_parse(frame))
            except (ValueError, IndexError, struct.error):
                pass
        self.changed()

    def open(self, loop):
        try:
            fd = os.open(PORT, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except FileNotFoundError:
            if not self.restarting:
                self.status = "No LoRa module: no ttyACM0"
            return False
        except PermissionError:
            self.status = "ttyACM0 is not this user's (the dialout group)"
            return False
        tty.setraw(fd)
        self.fd, self.buf, self.status = fd, b"", None
        loop.add_reader(fd, self.readable)
        os.write(fd, b"\xc3" * 32)                  # (wakes its API)
        self.write(pb_int(3, random.getrandbits(31)))   # want_config_id
        return True

    def close(self, why):
        if self.fd is not None:
            asyncio.get_running_loop().remove_reader(self.fd)
            os.close(self.fd)
        self.fd, self.me = None, None
        if not self.restarting:
            self.status = why

    async def run(self, changed):
        self.changed = changed
        loop = asyncio.get_running_loop()
        beat = 0.0
        while True:
            if self.fd is None:
                if self.open(loop):
                    beat = time.monotonic()
            elif self.restarting and time.monotonic() - self.restarting > 20:
                # (taken without a restart, as a firmware may): ask again
                self.restarting, self.status = False, None
                self.write(pb_int(3, random.getrandbits(31)))
            elif time.monotonic() - beat > 60:
                self.write(pb_bytes(7, b""))        # heartbeat
                beat = time.monotonic()
            changed()
            await asyncio.sleep(2)


def main() -> None:
    mesh = Mesh()

    def chat_lines():
        # (a log's lines: what flipctl.wrap measures, its font)
        if mesh.status or mesh.me is None:
            return flipctl.wrap(mesh.status or "Asking the module...")
        if not mesh.region:
            return flipctl.wrap("No region set: the module is silent until it "
                                "has one (Region)")
        lines = [f"{mesh.preset} on {mesh.region}"]
        if not mesh.said:
            lines.append("Nothing heard yet")
        for sender, to, text, pid, acked in mesh.said[-30:]:
            head = mesh.name(sender) + ("" if to == BROADCAST else " (to you)")
            waiting = " ..." if pid is not None and not acked else ""
            lines += flipctl.wrap(f"{head}: {text}{waiting}")
        return lines

    def node_rows():
        now = time.time()
        rows = [flipctl.pair(n[0] or "!%08x" % num,
                             "%d min" % ((now - n[2]) // 60) if n[2] else "")
                for num, n in sorted(mesh.nodes.items(),
                                     key=lambda kv: -kv[1][2])
                if num != mesh.me]
        return rows or [flipctl.text("No nodes yet", dim=True)]

    chat = flipctl.Log(lines=chat_lines, title="Mesh Chat",
                       buttons=["Close", "Nodes", "", "Region", "Send"])
    nodes = flipctl.Detail(rows=node_rows, buttons=["Back"])
    send = flipctl.Menu(items=lambda: [flipctl.item(s) for s in SAYINGS],
                        buttons=["Back", "", "", "", "Send"])
    codes = sorted(REGIONS)
    region = flipctl.Menu(
        items=lambda: [flipctl.item(REGIONS[c], "now" if REGIONS[c] ==
                                    mesh.region else "") for c in codes],
        buttons=["Back", "", "", "", "Set"])
    seen = [0]

    def changed():
        if len(mesh.said) != seen[0]:               # (to the newest)
            seen[0] = len(mesh.said)
            chat.offset = 1 << 20
        for view in (chat, nodes, send, region):
            view.redraw()

    @chat.on_key
    def _(key):
        if key is flipctl.Key.VIEW:
            nodes.show()
        elif key is flipctl.Key.RUN:
            send.show()
        elif key is flipctl.Key.EDIT:
            region.selected = next((i for i, c in enumerate(codes)
                                    if REGIONS[c] == mesh.region), 0)
            region.show()
        else:
            return False
        return True

    @nodes.on_key
    def _(key):
        if key in (flipctl.Key.BACK, flipctl.Key.ESCAPE):
            chat.show()
            return True
        return False

    @send.on_key
    def _(key):
        if key in (flipctl.Key.OK, flipctl.Key.RUN):
            mesh.say(SAYINGS[send.selected])
            changed()
        elif key not in (flipctl.Key.BACK, flipctl.Key.ESCAPE):
            return False
        chat.show()
        return True

    @region.on_key
    def _(key):
        if key in (flipctl.Key.OK, flipctl.Key.RUN):
            mesh.set_region(codes[region.selected])
        elif key not in (flipctl.Key.BACK, flipctl.Key.ESCAPE):
            return False
        chat.show()
        return True

    chat.run(mesh.run(changed))


if __name__ == "__main__":
    main()
