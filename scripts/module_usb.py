#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The USB devices of a GPIO module, talked to from Flipper OS with nothing
installed: a HackRF, a Proxmark, a u-blox receiver, MicroPython's prompt.

    sudo python3 module_usb.py list
    sudo python3 module_usb.py hackrf [--rate MSPS] [--freq MHZ] [--seconds S]
                                      [--lna DB] [--vga DB] [--at KHZ]...
    sudo python3 module_usb.py proxmark [--seconds S]
    sudo python3 module_usb.py gnss [--rate HZ] [--seconds S]
    sudo python3 module_usb.py python 'LINE' ...
    sudo python3 module_usb.py all [--seconds S] [--rate MSPS]

It runs on the device (or on any Linux computer with the real ones), as root
or whoever may open them. A line for each thing it finds, as
scripts/linux_check.py --module reads them:
    PORT VID:PID SPEED NAME             a device behind the module's hub
    hackrf VERSION BOARD                what it says it is
    hackrf rx MSPS MHZ MB SECONDS MB/S  received
    hackrf level KHZ DBFS               the level so far from the centre
    proxmark ping US                    a ping's round trip
    proxmark speed BYTES/S              its own test of the connection
    proxmark tag UID                    the card on its antenna
    gnss SENTENCES BYTES FIX LAT LON    a while of NMEA
    gnss sky SATELLITES USED            what it hears (UBX-NAV-SAT)
    python TEXT                         the prompt's answer
"all" runs the first three at once, each a program of its own: what a module's
USB has to carry. Standard library only.
"""
import argparse
import array
import cmath
import ctypes
import errno
import glob
import math
import os
import select
import struct
import subprocess
import sys
import termios
import time
import tty

HACKRF, PROXMARK, UBLOX = "1d50:6089", "9ac4:4b8f", "1546:01a9"
MICROPYTHON = "2e8a:0005"


def say(*words):
    print(*words, flush=True)


def attr(d, name):
    try:
        return open(f"{d}/{name}").read().strip()
    except OSError:
        return ""


def devices():
    """(port, "vid:pid", speed, name, its folder in sysfs)"""
    for d in sorted(glob.glob("/sys/bus/usb/devices/[0-9]*-[0-9]*")):
        if ":" not in os.path.basename(d) and attr(d, "idVendor"):
            yield (os.path.basename(d),
                   f"{attr(d, 'idVendor')}:{attr(d, 'idProduct')}",
                   attr(d, "speed"), attr(d, "product"), d)


def find(ids):
    for port, i, _, _, d in devices():
        if i == ids:
            return d
    sys.exit(f"module_usb: no {ids} on USB")


# ------------------------------------------------------------- usbfs

class Ctrl(ctypes.Structure):
    _fields_ = [("type", ctypes.c_uint8), ("request", ctypes.c_uint8),
                ("value", ctypes.c_uint16), ("index", ctypes.c_uint16),
                ("length", ctypes.c_uint16), ("timeout", ctypes.c_uint32),
                ("data", ctypes.c_void_p)]


class Urb(ctypes.Structure):
    _fields_ = [("type", ctypes.c_uint8), ("endpoint", ctypes.c_uint8),
                ("status", ctypes.c_int), ("flags", ctypes.c_uint),
                ("buffer", ctypes.c_void_p), ("length", ctypes.c_int),
                ("actual", ctypes.c_int), ("start_frame", ctypes.c_int),
                ("streams", ctypes.c_int), ("errors", ctypes.c_int),
                ("signr", ctypes.c_uint), ("context", ctypes.c_void_p)]


def ioc(d, nr, size):
    return d << 30 | size << 16 | ord("U") << 8 | nr


LIBC = ctypes.CDLL(None, use_errno=True)


def ioctl(fd, request, arg):
    """(by the C library's: Python's own hands the kernel a copy, and usbfs
    keeps a URB's address)"""
    n = LIBC.ioctl(fd, ctypes.c_ulong(request), ctypes.byref(arg))
    if n < 0:
        raise OSError(ctypes.get_errno(), os.strerror(ctypes.get_errno()))
    return n


CONTROL = ioc(3, 0, ctypes.sizeof(Ctrl))
SUBMITURB = ioc(2, 10, ctypes.sizeof(Urb))
DISCARDURB = ioc(0, 11, 0)
REAPURB = ioc(1, 12, ctypes.sizeof(ctypes.c_void_p))
CLAIM = ioc(2, 15, 4)
RELEASE = ioc(2, 16, 4)


class Usb:
    """a device through usbfs: its control transfers, a stream of its bulk
    ones, four on their way at a time"""

    def __init__(self, sysfs):
        path = f"/dev/bus/usb/{int(attr(sysfs, 'busnum')):03d}/" \
               f"{int(attr(sysfs, 'devnum')):03d}"
        self.fd = os.open(path, os.O_RDWR)
        ioctl(self.fd, CLAIM, ctypes.c_uint(0))

    def close(self):
        ioctl(self.fd, RELEASE, ctypes.c_uint(0))
        os.close(self.fd)

    def control(self, kind, request, value=0, index=0, data=b"", length=0):
        buf = ctypes.create_string_buffer(data, max(len(data), length, 1))
        c = Ctrl(kind, request, value, index, len(data) or length, 2000,
                 ctypes.addressof(buf))
        n = ioctl(self.fd, CONTROL, c)
        return buf.raw[:n]

    def stream(self, endpoint, size, seconds, take):
        """read for @seconds, @take each buffer: the bytes, how long"""
        bufs = [ctypes.create_string_buffer(size) for _ in range(4)]
        urbs = [Urb(3, endpoint, 0, 0, ctypes.addressof(b), size)
                for b in bufs]
        at = {ctypes.addressof(u): n for n, u in enumerate(urbs)}
        for u in urbs:
            ioctl(self.fd, SUBMITURB, u)
        total, t0, first, last = 0, time.monotonic(), None, None
        out = ctypes.c_void_p()
        while time.monotonic() - t0 < seconds:
            ioctl(self.fd, REAPURB, out)
            n = at[out.value]
            u = urbs[n]
            if u.status:
                raise OSError(-u.status, os.strerror(-u.status))
            last = time.monotonic()
            first = first or last
            total += u.actual
            take(memoryview(bufs[n])[:u.actual])
            ioctl(self.fd, SUBMITURB, u)
        for u in urbs:
            try:
                ioctl(self.fd, DISCARDURB, u)
            except OSError as e:
                if e.errno != errno.EINVAL:     # (done already)
                    raise
        for _ in urbs:
            ioctl(self.fd, REAPURB, out)
        # (from the first buffer's end to the last's)
        return total - size, (last or 0) - (first or 0)


# ------------------------------------------------------------ HackRF

class HackRF:
    OUT, IN = 0x40, 0xc0

    def __init__(self):
        self.usb = Usb(find(HACKRF))

    def set(self, request, value=0, index=0, data=b""):
        self.usb.control(self.OUT, request, value, index, data)

    def get(self, request, length, index=0):
        return self.usb.control(self.IN, request, 0, index, b"", length)

    def tune(self, rate, freq, lna, vga):
        self.set(6, data=struct.pack("<II", round(rate), 1))
        width = round(0.75 * rate)
        self.set(7, width & 0xffff, width >> 16)
        self.set(16, data=struct.pack("<II", int(freq // 1e6),
                                      round(freq % 1e6)))
        self.set(17, 0)                         # (no RF amplifier)
        self.get(19, 1, lna)
        self.get(20, 1, vga)

    def receive(self, seconds):
        keep = []

        def take(b):
            if len(keep) < 2:
                keep.append(bytes(b))
        self.set(1, 1)
        try:
            n, s = self.usb.stream(0x81, 262144, seconds, take)
        finally:
            self.set(1, 0)
        return n, s, keep[-1] if keep else b""


def level(iq, rate, off):
    """the level (dBFS) of what is @off Hz from the centre: one bin of a
    windowed DFT over @iq's first 32,768 samples"""
    n = min(len(iq) // 2, 32768)
    s = array.array("b", iq[:2 * n])
    w = cmath.exp(-2j * math.pi * off / rate)
    p, acc, gain = 1 + 0j, 0j, 0.0
    for k in range(n):
        h = 0.5 - 0.5 * math.cos(2 * math.pi * k / n)
        acc += complex(s[2 * k], s[2 * k + 1]) * p * h
        gain += h
        p *= w
    return 20 * math.log10(max(abs(acc) / gain / 128, 1e-6))


def hackrf(args):
    h = HackRF()
    board = h.get(14, 1)[0]
    say("hackrf", h.get(15, 255).decode(), board)
    rate, freq = args.rate * 1e6, args.freq * 1e6
    h.tune(rate, freq, args.lna, args.vga)
    n, s, iq = h.receive(args.seconds)
    h.usb.close()
    say(f"hackrf rx {args.rate:g} {args.freq:g} {n / 1e6:.1f} {s:.2f} "
          f"{n / 1e6 / s if s else 0:.2f}")
    for off in args.at or []:
        say(f"hackrf level {off:g} {level(iq, rate, off * 1e3):.1f}")


# ------------------------------------------------------ serial devices

def port_of(sysfs):
    found = glob.glob(f"{sysfs}/*:1.*/tty/ttyACM*")
    if not found:
        sys.exit(f"module_usb: no serial port on {os.path.basename(sysfs)}")
    return "/dev/" + os.path.basename(sorted(found)[0])


class Serial:
    def __init__(self, ids):
        self.fd = os.open(port_of(find(ids)), os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        self.buf = b""

    def write(self, b):
        while b:
            b = b[os.write(self.fd, b):]

    def more(self, end):
        left = end - time.monotonic()
        if left <= 0 or not select.select([self.fd], [], [], left)[0]:
            return False
        self.buf += os.read(self.fd, 65536)
        return True


def crc_a(b):
    crc = 0x6363
    for x in b:
        x ^= crc & 0xff
        x ^= (x << 4) & 0xff
        crc = (crc >> 8) ^ (x << 8) ^ (x << 3) ^ (x >> 4)
    return crc & 0xffff


class Proxmark(Serial):
    """its client's frames, the "NG" ones"""

    def __init__(self):
        super().__init__(PROXMARK)

    def send(self, cmd, data=b""):
        self.write(struct.pack("<IHH", 0x61334d50, len(data) | 0x8000, cmd) +
                   data + b"\x61\x33")

    def frame(self, end):
        while True:
            at = self.buf.find(b"PM3b")
            if at > 0:
                self.buf = self.buf[at:]
            if at >= 0 and len(self.buf) >= 10:
                n = struct.unpack_from("<H", self.buf, 4)[0] & 0x7fff
                if len(self.buf) >= n + 12:
                    f, self.buf = self.buf[:n + 12], self.buf[n + 12:]
                    status, _, cmd = struct.unpack_from("<bbH", f, 6)
                    return cmd, status, f[10:-2]
            if not self.more(end):
                return None, None, b""

    def ask(self, cmd, data=b"", seconds=3):
        self.send(cmd, data)
        end = time.monotonic() + seconds
        while True:
            got, status, b = self.frame(end)
            if got is None or got == cmd:
                return status, b


def proxmark(args):
    p = Proxmark()
    t0 = time.monotonic()
    status, b = p.ask(0x0109, bytes(range(32)))
    if status != 0 or b != bytes(range(32)):
        sys.exit(f"module_usb: the Proxmark's ping: {status} {b.hex()}")
    say(f"proxmark ping {(time.monotonic() - t0) * 1e6:.0f}")
    # its own speed test (hw status): frames as fast as they go
    ms = round(args.seconds * 1000)
    p.send(0x0108, struct.pack("<I", ms))
    n, t0, last = 0, None, 0
    end = time.monotonic() + args.seconds + 20
    while True:
        cmd, status, b = p.frame(end)
        if cmd is None:
            sys.exit("module_usb: the Proxmark's status did not end")
        if cmd == 0x0108:
            break
        if cmd == 0x0208:
            last = time.monotonic()
            if t0 is None:
                t0 = last                       # (from the first's end)
            else:
                n += len(b)
    say(f"proxmark speed {n / (last - t0):.0f}")
    # the card at 13.56 MHz: connect, select
    status, b = p.ask(0x0385, struct.pack("<IIIHH", 3, 0, 0, 0, 0))
    if status == 0 and len(b) >= 19 and b[2]:
        say("proxmark tag", b[4:4 + b[14]].hex())
    p.send(0x0430)                              # (its field off)
    os.close(p.fd)


def ubx(cls, i, data):
    b = struct.pack("<BBH", cls, i, len(data)) + data
    x = y = 0
    for c in b:
        x = (x + c) & 0xff
        y = (y + x) & 0xff
    return b"\xb5\x62" + b + bytes([x, y])


def sky(g):
    """the satellites a receiver hears, and those it uses"""
    g.buf = b""
    g.write(ubx(0x01, 0x35, b""))               # NAV-SAT, asked for
    end = time.monotonic() + 3
    while True:
        i = g.buf.find(b"\xb5\x62\x01\x35")
        if i >= 0 and len(g.buf) >= i + 6:
            n = struct.unpack_from("<H", g.buf, i + 4)[0]
            if len(g.buf) >= i + 8 + n:
                used = [struct.unpack_from("<I", g.buf, k + 8)[0] >> 3 & 1
                        for k in range(i + 14, i + 6 + n, 12)]
                return len(used), sum(used)
        if not g.more(end):
            return 0, 0


def gnss(args):
    g = Serial(UBLOX)
    if args.hz:                                 # CFG-VALSET: CFG-RATE-MEAS
        g.write(ubx(0x06, 0x8a, struct.pack("<BBHIH", 0, 1, 0, 0x30210001,
                                            round(1000 / args.hz))))
    end = time.monotonic() + args.seconds
    while g.more(end):
        pass
    lines, total = g.buf.split(b"\r\n"), len(g.buf)
    good = [x[x.index(b"$"):] for x in lines if b"$" in x]
    good = [x.decode(errors="replace") for x in good if b"*" in x]
    fix = next((x.split(",") for x in reversed(good)
                if x[3:6] == "GGA"), [""] * 7)
    seen = sky(g)
    if args.hz:                                 # (as it was)
        g.write(ubx(0x06, 0x8a, struct.pack("<BBHIH", 0, 1, 0, 0x30210001,
                                            1000)))
    os.close(g.fd)
    say(f"gnss {len(good)} {total} {fix[6] or 0} {fix[2]}{fix[3]} "
        f"{fix[4]}{fix[5]}")
    say("gnss sky", *seen)


def python(lines):
    s = Serial(MICROPYTHON)

    def prompt(seconds):
        end = time.monotonic() + seconds
        while not s.buf.endswith(b">>> ") and s.more(end):
            pass
        text, s.buf = s.buf.decode(errors="replace"), b""
        return text
    s.write(b"\x03\r\n")
    prompt(5)
    for line in lines:
        s.write(line.encode() + b"\r\n")
        for x in prompt(20).replace("\r", "").split("\n")[1:-1]:
            say("python", x)
    os.close(s.fd)


# ------------------------------------------------------------- the lot

def everything(args):
    me = [sys.executable, os.path.abspath(__file__)]
    same = ["--seconds", str(args.seconds)]
    jobs = [subprocess.Popen(me + [what] + same + more) for what, more in (
        ("hackrf", ["--rate", str(args.rate), "--freq", str(args.freq)]),
        ("proxmark", []),
        ("gnss", ["--hz", str(args.hz)]))]
    return any([job.wait() for job in jobs])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("what", choices=("list", "hackrf", "proxmark", "gnss",
                                     "python", "all"))
    ap.add_argument("line", nargs="*", help="for MicroPython's prompt")
    ap.add_argument("--rate", type=float, default=10, metavar="MSPS")
    ap.add_argument("--freq", type=float, default=100, metavar="MHZ")
    ap.add_argument("--seconds", type=float, default=3)
    ap.add_argument("--lna", type=int, default=24, metavar="DB")
    ap.add_argument("--vga", type=int, default=24, metavar="DB")
    ap.add_argument("--at", type=float, action="append", metavar="KHZ",
                    help="the level so far from the centre")
    ap.add_argument("--hz", type=float, default=0,
                    help="the GNSS receiver's solutions a second")
    args = ap.parse_args()
    if args.what == "list":
        for port, ids, speed, name, _ in devices():
            say(port, ids, speed, name)
    elif args.what == "python":
        python(args.line)
    else:
        return {"hackrf": hackrf, "proxmark": proxmark, "gnss": gnss,
                "all": everything}[args.what](args)


if __name__ == "__main__":
    sys.exit(main())
