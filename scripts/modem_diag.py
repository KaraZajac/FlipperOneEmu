#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Qualcomm DIAG from Flipper OS's shell: the 5G modem's diagnostic port
(the RM520N-GL's interface 0, option's ttyUSB0), as SCAT and QCSuper speak
it over USB, and as Rayhunter would on the device.

  modem_diag.py info                 its version, build, log ranges
  modem_diag.py capture [--seconds N] [--codes rayhunter|all|C,C...]
                        [--out FILE.qmdl]
                                     its log masks set (Rayhunter's 17 codes
                                     unless told), each log packet a line
                                     (`log CODE ...`), the packets kept as a
                                     QMDL (DIAG's frames, as Rayhunter's
                                     check tool reads them); the masks
                                     cleared at the end

The port: the modem's interface 0 found in sysfs (2c7c:0801), else
/dev/ttyUSB0. ModemManager leaves it alone (its Quectel plugin lists it as
ignored); root, or the dialout group, may open it. Standard library only;
for scripts/linux_check.py's modem checks, and as a start for an app's.
"""

import argparse
import glob
import os
import select
import struct
import sys
import termios
import time
import tty

# the log codes Rayhunter 0.13 turns on (its LOG_CODES_FOR_RAW_PACKET_
# LOGGING): GSM, GPRS, WCDMA and UMTS NAS signalling; LTE RRC, NR RRC; LTE
# NAS in the clear; IP traffic; LTE's ML1, MAC and LL1 logs
RAYHUNTER = (0x5226, 0x512f, 0x412f, 0xb0c0, 0xb821, 0x713a, 0xb0e2, 0xb0e3,
             0xb0ec, 0xb0ed, 0x11eb, 0xb17f, 0xb180, 0xb062, 0xb063, 0xb064,
             0xb114)
# ... and, for all: NAS as sent (EMM, ESM), 5GS NAS, NR's and LTE's cells
MORE = (0xb0ea, 0xb0eb, 0xb0e0, 0xb0e1, 0xb800, 0xb801, 0xb80a, 0xb80b,
        0xb814, 0xb0c1, 0xb0c2, 0xb822, 0xb823, 0xb97f)

NAMES = {0xb0c0: "LTE RRC", 0xb821: "NR RRC", 0xb0ec: "EMM in",
         0xb0ed: "EMM out", 0xb0ea: "EMM in (as sent)",
         0xb0eb: "EMM out (as sent)", 0xb0e2: "ESM in", 0xb0e3: "ESM out",
         0xb0e0: "ESM in (as sent)", 0xb0e1: "ESM out (as sent)",
         0xb80a: "5GMM in", 0xb80b: "5GMM out", 0xb800: "5GSM in",
         0xb801: "5GSM out", 0xb97f: "NR ML1 meas"}
# LTE RRC OTA's PDU numbers, by its log's version
RRC_26 = {1: "BCCH-BCH", 3: "BCCH-DL-SCH", 6: "MCCH", 7: "PCCH",
          8: "DL-CCCH", 9: "DL-DCCH", 10: "UL-CCCH", 11: "UL-DCCH"}
RRC_20 = {1: "BCCH-BCH", 2: "BCCH-DL-SCH", 4: "MCCH", 5: "PCCH",
          6: "DL-CCCH", 7: "DL-DCCH", 8: "UL-CCCH", 9: "UL-DCCH"}
# NR RRC OTA's PDU numbers, its versions 0x17 to 0x1c (as SCAT has them)
NR_RRC = {1: "BCCH-BCH", 2: "BCCH-DL-SCH", 3: "DL-CCCH", 4: "DL-DCCH",
          5: "MCCH", 6: "PCCH", 7: "UL-CCCH", 8: "UL-CCCH1", 9: "UL-DCCH",
          11: "RRCReconfiguration", 12: "RRCReconfigurationComplete"}
MM5G = {0x41: "Registration Request", 0x42: "Registration Accept",
        0x43: "Registration Complete", 0x44: "Registration Reject",
        0x45: "Deregistration Request (UE)", 0x47: "Deregistration Request",
        0x4c: "Service Request", 0x4d: "Service Reject",
        0x56: "Authentication Request", 0x57: "Authentication Response",
        0x58: "Authentication Reject", 0x5b: "Identity Request",
        0x5c: "Identity Response", 0x5d: "Security Mode Command",
        0x5e: "Security Mode Complete", 0x5f: "Security Mode Reject"}
EMM = {0x41: "Attach Request", 0x42: "Attach Accept",
       0x43: "Attach Complete", 0x44: "Attach Reject",
       0x45: "Detach Request", 0x46: "Detach Accept", 0x48: "TAU Request",
       0x49: "TAU Accept", 0x4a: "TAU Complete", 0x4b: "TAU Reject",
       0x4c: "Service Request", 0x4e: "Service Reject",
       0x52: "Authentication Request", 0x53: "Authentication Response",
       0x54: "Authentication Reject", 0x55: "Identity Request",
       0x56: "Identity Response", 0x5d: "Security Mode Command",
       0x5e: "Security Mode Complete", 0x5f: "Security Mode Reject",
       0x60: "EMM Status", 0x61: "EMM Information"}


def crc_x25(data):
    c = 0xffff
    for byte in data:
        c ^= byte
        for _ in range(8):
            c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    return c ^ 0xffff


def frame(payload):
    raw = payload + struct.pack("<H", crc_x25(payload))
    return raw.replace(b"\x7d", b"\x7d\x5d").replace(b"\x7e", b"\x7d\x5e") + \
        b"\x7e"


def unframe(raw):
    """a frame's payload (its CRC checked), or None"""
    data = bytearray()
    esc = False
    for byte in raw.rstrip(b"\x7e"):
        if byte == 0x7d:
            esc = True
            continue
        data.append(byte ^ 0x20 if esc else byte)
        esc = False
    if len(data) < 3 or crc_x25(data[:-2]) != struct.unpack("<H",
                                                            data[-2:])[0]:
        return None
    return bytes(data[:-2])


def port():
    for d in glob.glob("/sys/bus/usb/devices/*"):
        try:
            vid = open(d + "/idVendor").read().strip()
            pid = open(d + "/idProduct").read().strip()
        except OSError:
            continue
        if (vid, pid) == ("2c7c", "0801"):
            ttys = glob.glob(d + f"/{os.path.basename(d)}:1.0/ttyUSB*")
            if ttys:
                return "/dev/" + os.path.basename(ttys[0])
    return "/dev/ttyUSB0"


class Diag:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        self.buf = b""
        self.logs = []

    def frames(self, timeout):
        """the frames that come within @timeout"""
        end = time.monotonic() + timeout
        while True:
            while b"\x7e" in self.buf:
                raw, self.buf = self.buf.split(b"\x7e", 1)
                if raw:
                    yield raw + b"\x7e"
            left = end - time.monotonic()
            if left <= 0:
                return
            r, _, _ = select.select([self.fd], [], [], left)
            if r:
                try:
                    self.buf += os.read(self.fd, 65536)
                except BlockingIOError:
                    pass

    def request(self, payload, timeout=2.0):
        """its answer (log packets meanwhile kept)"""
        os.write(self.fd, frame(payload))
        for raw in self.frames(timeout):
            data = unframe(raw)
            if data is None:
                continue
            if data[0] == 0x10:
                self.logs.append(raw)
            elif data[0] in (payload[0], 0x13):
                return data
        return None


def masks(codes, ranges):
    """each equipment ID's mask, of its items, with @codes' bits"""
    out = {}
    for code in codes:
        e, i = code >> 12, code & 0xfff
        if i < ranges[e]:
            out.setdefault(e, bytearray((ranges[e] + 7) // 8))[i // 8] |= \
                1 << (i % 8)
    return out


def ranges_of(d):
    got = d.request(struct.pack("<B3xI", 0x73, 1))
    if not got or got[0] != 0x73 or len(got) < 12 + 64:
        sys.exit("modem_diag: no answer to LOG_CONFIG (its ID ranges)")
    return struct.unpack("<16I", got[12:12 + 64])


def info(d):
    v = d.request(b"\x00")
    if not v or v[0] != 0:
        sys.exit("modem_diag: no answer to the version request")
    print("version", v[1:12].decode(errors="replace"),
          v[12:20].decode(errors="replace"),
          v[39:47].decode(errors="replace").strip())
    b = d.request(b"\x7c")
    if b and b[0] == 0x7c:
        print("build", b[12:].split(b"\0")[0].decode(errors="replace"))
    print("ranges", " ".join(f"{e:x}:{n:#x}" for e, n in
                             enumerate(ranges_of(d)) if n))


def describe(code, body):
    name = NAMES.get(code, "")
    if code == 0xb0c0 and len(body) >= 20:
        v = body[0]
        if v >= 25:
            pci, earfcn, _, pdu, _, n = struct.unpack_from("<HIHBIH", body, 6)
        else:
            pci, earfcn, _, pdu, _, n = struct.unpack_from("<HIHBIH", body, 4)
        ch = (RRC_26 if v in (0x13, 0x1a, 0x1b) else RRC_20).get(pdu, pdu)
        return f"{name} v{v} {ch} PCI {pci} EARFCN {earfcn} len {n}"
    if code in (0xb0ec, 0xb0ed) and len(body) >= 6:
        nas = body[4:]
        what = EMM.get(nas[1], f"type {nas[1]:#x}")
        if nas[1] in (0x44, 0x4b, 0x4e) and len(nas) > 2:
            what += f" #{nas[2]}"
        elif nas[1] == 0x55 and len(nas) > 2:
            what += {1: " IMSI", 2: " IMEI", 3: " IMEISV"}.get(nas[2] & 7,
                                                               "")
        elif nas[1] == 0x5d and len(nas) > 2:
            what += f" EEA{nas[2] >> 4 & 7} EIA{nas[2] & 7}"
        return f"{name}: {what}"
    if code == 0xb821 and len(body) >= 35 and \
            struct.unpack_from("<I", body)[0] in (0x17, 0x18, 0x1a, 0x1c):
        pci, _, arfcn = struct.unpack_from("<HQI", body, 7)
        pdu, n = body[24], struct.unpack_from("<H", body, 29)[0]
        return f"{name} v{body[0]:#x} {NR_RRC.get(pdu, pdu)} PCI {pci} " \
            f"NR-ARFCN {arfcn} len {n}"
    if code == 0xb97f and len(body) >= 40 and \
            struct.unpack_from("<HH", body) == (9, 2):
        arfcn, pci, rsrp = struct.unpack_from("<I2xH4xI", body, 20)
        return f"{name} v2.9 NR-ARFCN {arfcn} PCI {pci} RSRP " \
            f"{(rsrp >> 7 & 0xff) - 256 + (rsrp & 0x7f) / 128:.1f} dBm"
    if code in (0xb80a, 0xb80b) and len(body) >= 10:
        nas = body[7:]
        what = MM5G.get(nas[2], f"type {nas[2]:#x}")
        if nas[2] in (0x44, 0x4d) and len(nas) > 3:
            what += f" #{nas[3]}"
        elif nas[2] == 0x5b and len(nas) > 3:
            what += {1: " SUCI", 3: " IMEI", 5: " IMEISV"}.get(nas[3] & 7, "")
        elif nas[2] == 0x5d and len(nas) > 3:
            what += f" NEA{nas[3] >> 4 & 7} NIA{nas[3] & 7}"
        return f"{name}: {what}"
    return f"{name} {len(body)} bytes".strip()


def capture(d, seconds, codes, out):
    ranges = ranges_of(d)
    d.request(struct.pack("<B3xI", 0x73, 0))            # (all off first)
    on = masks(codes, ranges)
    for e, m in sorted(on.items()):
        got = d.request(struct.pack("<B3xIII", 0x73, 3, e, ranges[e]) +
                        bytes(m))
        if not got or got[0] != 0x73 or struct.unpack_from("<I", got,
                                                           8)[0] != 0:
            sys.exit(f"modem_diag: its mask for equipment {e:#x} refused")
    print(f"logging {len(codes)} codes", flush=True)
    kept = d.logs
    d.logs = []
    for raw in d.frames(seconds):
        kept.append(raw)
    count = {}
    with open(out, "wb") if out else open(os.devnull, "wb") as f:
        for raw in kept:
            data = unframe(raw)
            if not data or data[0] != 0x10 or len(data) < 16:
                continue
            code = struct.unpack_from("<H", data, 6)[0]
            count[code] = count.get(code, 0) + 1
            f.write(raw)
            print(f"log {code:#06x} {describe(code, data[16:])}", flush=True)
    d.request(struct.pack("<B3xI", 0x73, 0))
    print("captured", sum(count.values()), " ".join(
        f"{c:#06x}:{n}" for c, n in sorted(count.items())))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("what", choices=("info", "capture"))
    ap.add_argument("--port")
    ap.add_argument("--seconds", type=float, default=30)
    ap.add_argument("--codes", default="rayhunter")
    ap.add_argument("--out")
    args = ap.parse_args()
    d = Diag(args.port or port())
    if args.what == "info":
        info(d)
        return
    codes = RAYHUNTER if args.codes == "rayhunter" else \
        RAYHUNTER + MORE if args.codes == "all" else \
        tuple(int(c, 16) for c in args.codes.split(","))
    capture(d, args.seconds, codes, args.out)


if __name__ == "__main__":
    main()
