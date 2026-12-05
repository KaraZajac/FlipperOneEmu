#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""BirriaSDR on the Flipper One's Wi-Fi chip as an app has it, in the device:
the chip borrowed from FlipCTL (its mt7921 claim), BirriaSDR's burst patch,
libbirriasdr's reads (through ctypes), the chip given back.

    sdr_read.py LIB [--burst BIRRIA_BURST] [--read MSPS,MHZ,OFF...]...

--read: reads of one's own in place of the check's three (READS): the rate
in MSps, the centre in MHz, and each offset to give the level at, in MHz.

A line for each thing it finds (scripts/linux_check.py reads them):
    claim STATUS                    FlipCTL's answer to POST /claim/mt7921
    burst OLD NEW BURST             the chip's address before and after the
                                    patch, and 0x84's bMaxBurst
    read MSPS MHZ STATE PACKETS DBFS...   a finite read: the firmware's state,
                                    the packets, the level at each offset asked
                                    (at fixed gain codes, LNA 1: the library's
                                    AGC, its default, moves them while a read
                                    runs, 6 dB every 20 ms this far below its
                                    target, so a level read from the first
                                    samples would depend on when they came)
    async SAMPLES GAPS RESULT       a recovering read, cancelled
    released DRIVER NET             the Wi-Fi's driver and interface, once
                                    given back
Standard library only.
"""
import ctypes
import glob
import math
import os
import socket
import subprocess
import sys
import threading
import time

DEV = "/sys/bus/usb/devices/2-1.1"
# (rate, centre, offsets): carriers of the emulator's scene at 2425, 2452.5
# and 5500 MHz, and a quiet offset beside each
READS = [(40e6, 2437e6, (-12e6, 15.5e6, 5e6)),
         (10e6, 2427e6, (-2e6, 3e6)),
         (80e6, 5510e6, (-10e6, 7e6))]


def say(*words):
    print(*words, flush=True)


def claim():
    """FlipCTL's mt7921 claim, held while its socket is open"""
    run = os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}")
    s = socket.socket(socket.AF_UNIX)
    s.connect(os.path.join(run, "flipctl.sock"))
    s.sendall(b"POST /claim/mt7921 HTTP/1.1\r\nHost: flipctl\r\n"
              b"Content-Length: 0\r\n\r\n")
    f = s.makefile("rb")
    status = f.readline().decode().split()
    while f.readline().strip():
        pass
    body = f.readline().decode().strip()
    say("claim", status[1] if len(status) > 1 else "?", body)
    return s if status[1:2] == ["200"] else None


def address():
    try:
        return "%s.%s" % tuple(open(f"{DEV}/{n}").read().strip()
                               for n in ("busnum", "devnum"))
    except OSError:
        return None


def burst(path):
    """birria_burst, as the FPV Receiver runs it: the descriptor patched,
    the chip enumerated again (a new address, its node still ours)"""
    before = address()
    subprocess.run([path], timeout=30)
    now = before
    for _ in range(100):
        now = address()
        if now and now != before:
            bus, dev = now.split(".")
            node = "/dev/bus/usb/%03d/%03d" % (int(bus), int(dev))
            if os.path.exists(node) and os.stat(node).st_uid == os.getuid():
                break
        time.sleep(0.1)
    out = subprocess.run(["lsusb", "-v", "-d", "0e8d:7961"],
                         capture_output=True, text=True).stdout.split("\n")
    mb = "?"
    for i, line in enumerate(out):
        if "bEndpointAddress     0x84" in line:
            for more in out[i:i + 12]:
                if "bMaxBurst" in more:
                    mb = more.split()[-1]
                    break
            break
    say("burst", before, now, mb)


def level(buf, n, rate, off):
    """dBFS of a carrier at @off: a DFT's bin over the first n samples"""
    w = -2 * math.pi * off / rate
    re = im = 0.0
    for k in range(n):
        i, q = buf[2 * k], buf[2 * k + 1]
        c, s = math.cos(w * k), math.sin(w * k)
        re += i * c - q * s
        im += i * s + q * c
    return 20 * math.log10(math.hypot(re, im) / n / 8191 + 1e-12)


class Gain(ctypes.Structure):
    _fields_ = [("lna", ctypes.c_uint8), ("lpf", ctypes.c_uint8),
                ("digital", ctypes.c_uint8)]


class Stats(ctypes.Structure):
    _fields_ = [("samples", ctypes.c_uint64), ("packets", ctypes.c_uint64),
                ("usb_bytes", ctypes.c_uint64),
                ("firmware_state", ctypes.c_uint32),
                ("dma_errors", ctypes.c_uint32), ("stage", ctypes.c_int),
                ("reset_error", ctypes.c_int)]


def reads(lib, todo=READS):
    lib.birriasdr_strerror.restype = ctypes.c_char_p
    lib.birriasdr_set_sample_rate.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.birriasdr_set_center_freq.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
    lib.birriasdr_set_recovery.argtypes = [ctypes.c_void_p, ctypes.c_uint32,
                                           ctypes.c_void_p, ctypes.c_void_p]
    dev = ctypes.c_void_p()
    r = lib.birriasdr_open(ctypes.byref(dev), 0)
    if r < 0:
        say("open", r, lib.birriasdr_strerror(r).decode())
        return
    n = 65536
    buf = (ctypes.c_int16 * (2 * n))()
    # (manual gain: the codes the library's AGC starts from, held)
    r = lib.birriasdr_set_tuner_gain_mode(dev, 1)
    if r == 0:
        r = lib.birriasdr_set_gain_codes(dev, ctypes.byref(Gain(1, 0, 0)))
    if r < 0:
        say("gain", r, lib.birriasdr_strerror(r).decode())
    for rate, centre, offsets in todo:
        lib.birriasdr_set_sample_rate(dev, int(rate))
        lib.birriasdr_set_center_freq(dev, int(centre))
        got, st = ctypes.c_uint32(), Stats()
        r = lib.birriasdr_read_sync(dev, buf, n // 2, ctypes.byref(got))
        lib.birriasdr_get_stream_stats(dev, ctypes.byref(st))
        levels = ["%.1f" % level(buf, min(got.value, 4096), rate, off)
                  for off in offsets] if r == 0 else [str(r)]
        say("read", int(rate / 1e6), "%g" % (centre / 1e6), st.firmware_state,
            st.packets, *levels)
    # a recovering read (the library's backpressure), cancelled after 3 s
    cb_t = ctypes.CFUNCTYPE(None, ctypes.POINTER(ctypes.c_int16),
                            ctypes.c_uint32, ctypes.c_uint64, ctypes.c_void_p)
    rcb_t = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p)
    seen = {"n": 0, "next": 0, "gaps": 0}

    def got(iq, count, first, ctx):
        seen["gaps"] += first != seen["next"]
        seen["next"] = first + count
        seen["n"] += count

    def gap(event, ctx):
        seen["gaps"] += 1

    cb, rcb = cb_t(got), rcb_t(gap)
    lib.birriasdr_set_recovery(dev, 3, rcb, None)
    lib.birriasdr_set_sample_rate(dev, 20000000)
    lib.birriasdr_set_center_freq(dev, 2437000000)
    threading.Timer(3, lambda: lib.birriasdr_cancel_async(dev)).start()
    r = lib.birriasdr_read_async(dev, cb, None, 0, 0)
    say("async", seen["n"], seen["gaps"], r)
    lib.birriasdr_close(dev)


def main():
    args = sys.argv[1:]
    held = claim()
    if not held:
        return 1
    try:
        if "--burst" in args:
            burst(args[args.index("--burst") + 1])
        mine = [[float(x) for x in args[i + 1].split(",")]
                for i, a in enumerate(args) if a == "--read"]
        reads(ctypes.CDLL(args[0]),
              [(r * 1e6, c * 1e6, tuple(o * 1e6 for o in offs))
               for r, c, *offs in mine] or READS)
    finally:
        held.close()                    # (the chip given back)
    # the Wi-Fi up again: its driver bound, and its interface registered,
    # which mt7921u does after its probe, in its own time (an rfkill block
    # before that hangs it, as FlipCTL warns)
    driver, net = "-", "-"
    for _ in range(120):
        found = glob.glob(f"{DEV}:1.3/driver")
        nets = glob.glob(f"{DEV}:1.3/net/*")
        if found and nets:
            driver = os.path.basename(os.readlink(found[0]))
            net = os.path.basename(nets[0])
            break
        time.sleep(0.5)
    say("released", driver, net)
    return 0


if __name__ == "__main__":
    sys.exit(main())
