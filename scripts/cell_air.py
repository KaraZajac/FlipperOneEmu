#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The cell's air for an emulated Flipper One's 5G modem (run --modem): the
network around the RM520N-GL, as the modem's DIAG logs it.

The modem's model (rm520n.c) serves Qualcomm's DIAG on its interface 0
(ttyUSB0) as the module's firmware does: it answers a client's requests and
sends it the log packets whose codes it turned on. What those carry comes
from here, through the device's cell-air.sock (the launcher makes it with
--modem):
- the LTE RRC messages the modem hears and sends (0xB0C0, log version 26:
  UPER, as TS 36.331 has them);
- its NAS messages (TS 24.301): EMM's (0xB0EC in, 0xB0ED out) and ESM's
  (0xB0E2, 0xB0E3) in the clear, as the firmware logs them even when they
  went ciphered; and, once security is on, as sent (0xB0EA/0xB0EB,
  0xB0E0/0xB0E1);
- its measurement of the cell it is on (LTE ML1's serving cell measurement,
  0xB17F, version 5: RSRP, RSRQ, RSSI; NR ML1's measurement database update,
  0xB97F, version 2.9: RSRP, RSRQ);
- the cell it is on, which the model's QMI and AT answers give from then on
  (an NR cell alone on 5G standalone), and NAS's indications tell
  ModemManager;
- and on 5G standalone, NR's RRC messages (0xB821, log version 0x1a: UPER,
  as TS 38.331 has them) and its 5GS NAS messages (TS 24.501): 5GMM's
  (0xB80A in, 0xB80B out) in the clear, as SCAT reads them;
- SMS for the modem, in those NAS messages' transport (SMS over SGs on LTE,
  SMS over NAS on 5G: TS 24.011's CP and RP layers, TS 23.040's TPDUs), one
  a location server's SUPL INIT (OMA's ULP, UPER); and a location server's
  requests, in theirs (TS 37.355's LPP, UPER). Each SMS reaches the modem
  itself too, which takes it as the module does (rm520n.c's WMS: stored
  and told to ModemManager, or thrown away). --listen takes the modem's own
  (each logged as sent: SMS-SUBMIT in RP-DATA, the network's RP-ACK) and
  prints them; --echo sends each back, from its recipient;
- where its GNSS receiver is, for a scenario that takes the device on a
  journey (ModemManager has the fix 30 s on).

A scenario plays both sides, the network's and the modem's (what it would
answer). Some are a network as it should be (an attach, a commute, an IMSI
asked for as networks ask), some a cell-site simulator's tricks: an IMSI
asked for before any authentication, a release to 2G or 3G, broadcast
priorities that push to 2G, null ciphering, a flood of rejects, paging by
IMSI; on 5G, an identity asked for before authentication, a reject that
turns the modem's 5G off, a release to LTE, null ciphering, a SUCI that
hides nothing; a "silent" SMS, commands for the SIM card, the network asking
where the modem is. Each says what Rayhunter (0.13) makes of it (--list): of
5G, SMS and LPP, nothing, as it reads none of them.

--qmdl FILE writes a scenario's log packets as a QMDL file instead (DIAG's
frames, as the modem would send them), for Rayhunter's check tool, SCAT or
QCSuper, with no emulator at all.

usage: scripts/cell_air.py [-n NAME] [--wait] [--repeat N] SCENARIO...
       scripts/cell_air.py [-n NAME] [SCENARIO...] --listen SECONDS [--echo]
       scripts/cell_air.py --qmdl FILE SCENARIO...
       scripts/cell_air.py --list

Standard library only.
"""

import argparse
import hashlib
import json
import pathlib
import random
import select
import socket
import struct
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent

# the cells: the home network's (the model's own, as it starts: MCC 001,
# MNC 01, the ITU's test network), its neighbours, a stranger's
HOME = {"mcc": 1, "mnc": 1, "tac": 10783, "eci": 0x01a2b03, "pci": 101,
        "earfcn": 1850, "nr_arfcn": 636666, "rsrp": -78, "rsrq": -9,
        "rssi": -65, "snr": 18, "name": "FlipperOneEmu"}
STREET = [dict(HOME, eci=0x01a2b04, pci=102, rsrp=-84, rsrq=-10, rssi=-70,
               snr=14),
          dict(HOME, tac=10784, eci=0x01a2c01, pci=211, earfcn=6300,
               nr_arfcn=0, rsrp=-91, rsrq=-11, rssi=-76, snr=9),
          dict(HOME, tac=10784, eci=0x01a2c02, pci=212, earfcn=6300,
               nr_arfcn=0, rsrp=-88, rsrq=-10, rssi=-73, snr=11),
          dict(HOME, tac=10785, eci=0x01a2d07, pci=305, earfcn=3050,
               rsrp=-80, rsrq=-9, rssi=-66, snr=16)]
# a cell-site simulator's: the home network's PLMN and name, a TAC of its
# own, loud (near), no NR beside it
FAKE = {"mcc": 1, "mnc": 1, "tac": 4242, "eci": 0x0000a01, "pci": 37,
        "earfcn": 1650, "nr_arfcn": 0, "rsrp": -52, "rsrq": -6, "rssi": -40,
        "snr": 27, "name": "FlipperOneEmu"}
# a catcher that copies the home cell's identity (its PLMN, its ECI), on a
# PCI and channel of its own (the real cell keeps its own), and a TAC of its
# own (so that the modem updates its tracking area with it)
CLONE = dict(FAKE, eci=HOME["eci"])
# where the device is: home (as `run --gnss` puts it in these tests), and a
# city 390 km away
PARIS = (48.85826, 2.29450)
LYON = (45.76400, 4.83570)
ABROAD = {"mcc": 1, "mnc": 2, "tac": 300, "eci": 0x0b00301, "pci": 150,
          "earfcn": 3100, "nr_arfcn": 0, "rsrp": -86, "rsrq": -11,
          "rssi": -72, "snr": 10, "name": "Roaming Partner"}

# DIAG's log codes
LOG_LTE_RRC = 0xB0C0
LOG_LTE_ML1_SERVING = 0xB17F
EMM_IN, EMM_OUT, EMM_SEC_IN, EMM_SEC_OUT = 0xB0EC, 0xB0ED, 0xB0EA, 0xB0EB
ESM_IN, ESM_OUT, ESM_SEC_IN, ESM_SEC_OUT = 0xB0E2, 0xB0E3, 0xB0E0, 0xB0E1

# 0xB0C0's version 26: its PDU numbers (channels)
RRC_VERSION = 26
BCCH_BCH, BCCH_DL_SCH, PCCH, DL_CCCH, DL_DCCH, UL_CCCH, UL_DCCH = \
    1, 3, 7, 8, 9, 10, 11
CHANNEL = {BCCH_BCH: "BCCH-BCH", BCCH_DL_SCH: "BCCH-DL-SCH", PCCH: "PCCH",
           DL_CCCH: "DL-CCCH", DL_DCCH: "DL-DCCH", UL_CCCH: "UL-CCCH",
           UL_DCCH: "UL-DCCH"}


def lte_band(earfcn):
    """an LTE channel's band (TS 36.101's downlink EARFCNs, the common ones)"""
    for lo, hi, band in ((0, 599, 1), (600, 1199, 2), (1200, 1949, 3),
                         (1950, 2399, 4), (2400, 2649, 5), (2750, 3449, 7),
                         (3450, 3799, 8), (5010, 5179, 12), (6150, 6449, 20),
                         (9210, 9659, 28), (37750, 38249, 38),
                         (38650, 39649, 40), (39650, 41589, 41)):
        if lo <= earfcn <= hi:
            return band
    return 1


# ------------------------------------------------------------ LTE RRC (UPER)

class Bits:
    """an unaligned PER (UPER, X.691) encoding, bit by bit"""

    def __init__(self):
        self.v = 0
        self.n = 0

    def put(self, value, width):
        assert width == 0 and value == 0 or 0 <= value < 1 << width, \
            (value, width)
        self.v = self.v << width | value
        self.n += width
        return self

    def bool(self, b):
        return self.put(1 if b else 0, 1)

    def int(self, value, lo, hi):
        """a constrained whole number (and a SEQUENCE OF's size)"""
        assert lo <= value <= hi, (value, lo, hi)
        return self.put(value - lo, (hi - lo).bit_length())

    def enum(self, index, count, ext=False):
        """an ENUMERATED's (or a CHOICE's) index, its extension bit first
        if it has an extension marker (always 0: a root's)"""
        if ext:
            self.put(0, 1)
        return self.put(index, (count - 1).bit_length())

    choice = enum

    def octets(self, data):
        """an OCTET STRING with no size constraint: its length, then it"""
        if len(data) < 128:
            self.put(len(data), 8)
        else:
            self.put(0b10 << 14 | len(data), 16)
        for byte in data:
            self.put(byte, 8)
        return self

    def bytes(self):
        """the message, padded to an octet (an empty one: one octet)"""
        n = max(8, (self.n + 7) // 8 * 8)
        return (self.v << (n - self.n)).to_bytes(n // 8, "big")


def ml1_serving(c):
    """LTE ML1's serving cell measurement and evaluation (0xB17F), its version
    5 (as SCAT and Rayhunter read it): the cell's EARFCN, PCI, RSRP (measured
    and averaged), RSRQ and RSSI, in sixteenths of a dB above their floors"""
    def q(value, floor):
        return int(round((value - floor) * 16))
    return struct.pack("<BBHIHH7I", 5, 1, 0, c["earfcn"], c["pci"] | 7 << 9, 0,
                       q(c["rsrp"], -180), q(c["rsrp"], -180),
                       q(c["rsrq"], -30), q(c["rssi"], -110) << 10, 0, 0, 0)


def plmn_identity(b, c):
    b.bool(True)                                # (its MCC, present)
    for d in f"{c['mcc']:03d}":
        b.int(int(d), 0, 9)
    mnc = f"{c['mnc']:0{c.get('mnc_digits', 2)}d}"
    b.int(len(mnc), 2, 3)
    for d in mnc:
        b.int(int(d), 0, 9)


def mib(sfn):
    """BCCH-BCH's MasterInformationBlock: 20 MHz, its frame number"""
    b = Bits()
    b.enum(5, 6)                                # dl-Bandwidth: n100
    b.enum(0, 2).enum(2, 4)                     # phich: normal, one
    b.put(sfn >> 2 & 0xff, 8)                   # systemFrameNumber
    b.int(0, 0, 31)                             # schedulingInfoSIB1-BR-r13
    b.bool(False)                               # systemInfoUnchanged-BR-r15
    b.choice(0, 2).put(0, 2)                    # partEARFCN-17: spare
    b.put(0, 1)                                 # spare
    return b.bytes()


# SIB-Type's indices (sibType3 0 ...); an SI message's periodicity (rf8 0,
# rf16 1, rf32 2, rf64 3 ...): SIB2 in the first, always
SIB3, SIB5, SIB6, SIB7 = 0, 2, 3, 4
SCHED_FULL = ((1, ()), (2, (SIB3,)), (3, (SIB5,)))
SCHED_SIB2_ONLY = ((1, ()),)


def sib1(c, sched=SCHED_FULL, tag=3, csg=False):
    """BCCH-DL-SCH's SystemInformationBlockType1: the cell's PLMN, TAC and
    identity, its SI messages' schedule"""
    b = Bits()
    b.choice(0, 2).choice(1, 2)                 # c1: its SIB1
    b.put(0b000, 3)                             # (no p-Max, TDD, extension)
    b.put(0, 1)                                 # cellAccessRelatedInfo:
    b.int(1, 1, 6)                              # (no CSG identity) a PLMN
    plmn_identity(b, c)
    b.enum(1, 2)                                # notReserved
    b.put(c["tac"], 16)
    b.put(c["eci"], 28)
    b.enum(1, 2)                                # cellBarred: notBarred
    b.enum(0, 2)                                # intraFreqReselection: allowed
    b.bool(csg)                                 # csg-Indication
    b.put(0, 1)                                 # cellSelectionInfo:
    b.int(-64, -70, -22)                        # q-RxLevMin, -128 dBm
    b.int(lte_band(c["earfcn"]), 1, 64)         # freqBandIndicator
    b.int(len(sched), 1, 32)                    # schedulingInfoList
    for period, sibs in sched:
        b.enum(period, 7)
        b.int(len(sibs), 0, 31)
        for t in sibs:
            b.enum(t, 16, ext=True)
    b.enum(3, 7)                                # si-WindowLength: ms10
    b.int(tag, 0, 31)                           # systemInfoValueTag
    return b.bytes()


def sib3(priority=5):
    """SIB3: the serving frequency's reselection priority among them"""
    def enc(b):
        b.put(0, 1)                             # (no extension)
        b.put(0, 1).enum(4, 16)                 # q-Hyst dB4
        b.put(1, 1)                             # servingFreqInfo:
        b.int(10, 0, 31)                        # s-NonIntraSearch
        b.int(6, 0, 31)                         # threshServingLow
        b.int(priority, 0, 7)                   # cellReselectionPriority
        b.put(0b0110, 4)                        # intraFreq: (s-IntraSearch,
        b.int(-64, -70, -22)                    # allowedMeasBandwidth)
        b.int(20, 0, 31)                        # s-IntraSearch
        b.enum(3, 6)                            # mbw50
        b.bool(True)                            # presenceAntennaPort1
        b.put(0b01, 2)                          # neighCellConfig
        b.int(1, 0, 7)                          # t-ReselectionEUTRA
    return 1, enc


def sib7(priority, arfcn=512):
    """SIB7: GERAN's carriers (DCS 1800, from @arfcn) and their priority"""
    def enc(b):
        b.put(0, 1)                             # (no extension)
        b.put(0b01, 2)                          # (no SF; its carriers)
        b.int(2, 0, 7)                          # t-ReselectionGERAN
        b.int(1, 1, 16)
        b.put(0, 1)                             # CarrierFreqsInfoGERAN:
        b.int(arfcn, 0, 1023)                   # startingARFCN
        b.enum(0, 2)                            # dcs1800
        b.choice(1, 3)                          # equallySpacedARFCNs:
        b.int(1, 1, 8).int(3, 0, 31)            # 1 apart, 3 more
        b.put(0b10, 2)                          # commonInfo: its priority
        b.int(priority, 0, 7)
        b.put(0xff, 8)                          # ncc-Permitted
        b.int(10, 0, 45)                        # q-RxLevMin
        b.int(8, 0, 31).int(4, 0, 31)           # threshX-High, threshX-Low
    return 5, enc


def system_information(*sibs):
    """BCCH-DL-SCH's SystemInformation: its SIBs (an index in
    sib-TypeAndInfo, sib2 0 ... sib7 5; its encoder)"""
    b = Bits()
    b.choice(0, 2).choice(0, 2)                 # c1: systemInformation
    b.choice(0, 2)                              # systemInformation-r8
    b.put(0, 1)                                 # (no extension)
    b.int(len(sibs), 1, 32)
    for index, enc in sibs:
        b.choice(index, 10, ext=True)
        enc(b)
    return b.bytes()


def paging(records):
    """PCCH's Paging: each record ("s-tmsi", MMEC, M-TMSI) or ("imsi",
    DIGITS), the PS domain's"""
    b = Bits()
    b.choice(0, 2)                              # c1 (paging, its one)
    b.put(0b1000, 4)                            # (its pagingRecordList alone)
    b.int(len(records), 1, 16)
    for r in records:
        b.put(0, 1)                             # (no extension)
        if r[0] == "s-tmsi":
            b.choice(0, 2, ext=True).put(r[1], 8).put(r[2], 32)
        else:
            b.choice(1, 2, ext=True).int(len(r[1]), 6, 21)
            for d in r[1]:
                b.int(int(d), 0, 9)
        b.enum(0, 2)                            # cn-Domain: ps
    return b.bytes()


def connection_request(rng, s_tmsi=None, cause=3):
    """UL-CCCH's RRCConnectionRequest (establishmentCause: 2 mt-Access,
    3 mo-Signalling, 4 mo-Data), by S-TMSI or a random value"""
    b = Bits()
    b.choice(0, 2).choice(1, 2)                 # c1: rrcConnectionRequest
    b.choice(0, 2)                              # its r8
    if s_tmsi:
        b.choice(0, 2).put(s_tmsi[0], 8).put(s_tmsi[1], 32)
    else:
        b.choice(1, 2).put(rng.getrandbits(40), 40)
    b.enum(cause, 8)
    b.put(0, 1)                                 # spare
    return b.bytes()


def connection_setup(tid=0):
    """DL-CCCH's RRCConnectionSetup: SRB1 with its defaults, the MAC's"""
    b = Bits()
    b.choice(0, 2).choice(3, 4)                 # c1: rrcConnectionSetup
    b.int(tid, 0, 3)
    b.choice(0, 2).choice(0, 8)                 # its r8
    b.put(0, 1)                                 # (no extension)
    b.put(0, 1)                                 # radioResourceConfigDedicated:
    b.put(0b100100, 6)                          # its SRBs, its MAC's
    b.int(1, 1, 2)
    b.put(0, 1).put(0b11, 2)                    # SRB-ToAddMod:
    b.int(1, 1, 2)                              # SRB1
    b.choice(1, 2).choice(1, 2)                 # RLC's, its channel's: default
    b.choice(1, 2)                              # mac-MainConfig: default
    return b.bytes()


def connection_reject(wait=16, deprioritise=None):
    """DL-CCCH's RRCConnectionReject: its waitTime (s); @deprioritise:
    ("frequency" or "e-utra", minutes), its frequency or all of E-UTRA
    ranked lowest for so long (deprioritisationReq-r11, in its v1130 IEs)"""
    b = Bits()
    b.choice(0, 2).choice(2, 4)                 # c1: rrcConnectionReject
    b.choice(0, 2).choice(0, 4)                 # its r8
    b.bool(deprioritise is not None)
    b.int(wait, 1, 16)
    if deprioritise:
        b.put(0b01, 2)                          # v8a0's: its next
        b.put(0b01, 2)                          # v1020's: its next
        b.put(0b10, 2)                          # v1130's: deprioritisationReq
        kind, minutes = deprioritise
        b.enum(("frequency", "e-utra").index(kind), 2)
        b.enum((5, 10, 15, 30).index(minutes), 4)
    return b.bytes()


def dl_dcch(index, body):
    b = Bits()
    b.choice(0, 2).choice(index, 16)
    body(b)
    return b.bytes()


def ul_dcch(index, body):
    b = Bits()
    b.choice(0, 2).choice(index, 16)
    body(b)
    return b.bytes()


def setup_complete(nas, tid=0):
    """UL-DCCH's RRCConnectionSetupComplete, its first NAS message"""
    def body(b):
        b.int(tid, 0, 3)
        b.choice(0, 2).choice(0, 4)             # its r8
        b.put(0b00, 2)                          # (no registeredMME, extension)
        b.int(1, 1, 6)                          # selectedPLMN-Identity
        b.octets(nas)
    return ul_dcch(4, body)


def dl_information(nas, tid=0):
    """DL-DCCH's DLInformationTransfer, a NAS message"""
    def body(b):
        b.int(tid, 0, 3)
        b.choice(0, 2).choice(0, 4)             # its r8
        b.put(0, 1)                             # (no extension)
        b.choice(0, 3).octets(nas)              # dedicatedInfoNAS
    return dl_dcch(1, body)


def ul_information(nas):
    """UL-DCCH's ULInformationTransfer, a NAS message"""
    def body(b):
        b.choice(0, 2).choice(0, 4)             # its r8
        b.put(0, 1)
        b.choice(0, 3).octets(nas)
    return ul_dcch(9, body)


def security_mode_command(eea, eia, tid=0):
    """DL-DCCH's SecurityModeCommand: AS security's algorithms (EEA0-3,
    EIA0-3)"""
    def body(b):
        b.int(tid, 0, 3)
        b.choice(0, 2).choice(0, 4)             # its r8
        b.put(0, 1)                             # (no extension)
        b.put(0, 1)                             # securityConfigSMC:
        b.enum(eea, 8, ext=True).enum(eia, 8, ext=True)
    return dl_dcch(6, body)


def security_mode_complete(tid=0):
    def body(b):
        b.int(tid, 0, 3)
        b.choice(0, 2)                          # its r8
        b.put(0, 1)
    return ul_dcch(5, body)


# T320's values (minutes): how long a release's dedicated priorities hold
T320_MINUTES = (5, 10, 20, 30, 60, 120, 180)


def connection_release(cause=1, redirect=None, tid=0, idle=None):
    """DL-DCCH's RRCConnectionRelease (releaseCause: 0 loadBalancingTAU-
    required, 1 other); @redirect ("eutra", EARFCN), ("geran", ARFCN, DCS
    1800's) or ("utra-fdd", UARFCN): where to go; @idle, dedicated
    priorities (IdleModeMobilityControlInfo): {"eutra": [(EARFCN, p)],
    "geran": [(ARFCN, p)] (DCS 1800's), "utra": [(UARFCN, p)] (FDD's),
    "t320": minutes}, which replace the broadcast ones for T320"""
    def body(b):
        b.int(tid, 0, 3)
        b.choice(0, 2).choice(0, 4)             # its r8
        b.put(1 if redirect else 0, 1).put(1 if idle else 0, 1).put(0, 1)
        b.enum(cause, 4)
        if redirect:
            kind, ch = redirect
            if kind == "eutra":
                b.choice(0, 6, ext=True).int(ch, 0, 65535)
            elif kind == "geran":
                b.choice(1, 6, ext=True).int(ch, 0, 1023).enum(0, 2)
                b.choice(0, 3).int(0, 0, 31)    # (no more ARFCNs)
            else:
                b.choice(2, 6, ext=True).int(ch, 0, 16383)
        if idle:
            eutra, geran, utra, t320 = (idle.get(k) for k in
                                        ("eutra", "geran", "utra", "t320"))
            b.put(0, 1)                         # (no extension)
            for present in (eutra, geran, utra, None, None, None, t320):
                b.bool(present is not None)
            if eutra:
                b.int(len(eutra), 1, 8)
                for earfcn, priority in eutra:
                    b.int(earfcn, 0, 65535).int(priority, 0, 7)
            if geran:
                b.int(len(geran), 1, 16)
                for arfcn, priority in geran:
                    b.int(arfcn, 0, 1023).enum(0, 2)
                    b.choice(0, 3).int(0, 0, 31)
                    b.int(priority, 0, 7)
            if utra:
                b.int(len(utra), 1, 16)
                for uarfcn, priority in utra:
                    b.int(uarfcn, 0, 16383).int(priority, 0, 7)
            if t320 is not None:
                b.enum(T320_MINUTES.index(t320), 8)
    return dl_dcch(5, body)


# ------------------------------------------------------------- NAS (EPS)

def bcd_plmn(mcc, mnc, digits=2):
    m, n = f"{mcc:03d}", f"{mnc:0{digits}d}"
    n3 = int(n[2]) if digits == 3 else 0xf
    return bytes([int(m[1]) << 4 | int(m[0]), n3 << 4 | int(m[2]),
                  int(n[1]) << 4 | int(n[0])])


def mobile_identity(digits, kind):
    """a mobile identity of digits (TS 24.008 10.5.1.4; its type: 1 IMSI, 2
    IMEI, 3 IMEISV; EPS mobile identity's IMSI the same), length first"""
    d = [int(x) for x in digits]
    odd = len(d) % 2
    out = [d[0] << 4 | odd << 3 | kind]
    rest = d[1:] + ([] if odd else [0xf])
    out += [rest[i + 1] << 4 | rest[i] for i in range(0, len(rest), 2)]
    return bytes([len(out)] + out)


def imsi_identity(imsi):
    return mobile_identity(imsi, 1)


class UE:
    """the modem's side: its IMSI, its GUTI (MCC/MNC, MME group and code,
    M-TMSI), its NAS security context"""

    def __init__(self, imsi, rng):
        self.imsi = imsi
        self.rng = rng
        self.mmegi, self.mmec = 0x8001, 0x01
        self.mtmsi = 0xc0ffee01
        self.guti_known = True                  # (attached before)
        self.ksi = 1
        self.secure = None                      # (EEA, EIA) once NAS security
        self.ul = self.dl = 0                   # NAS COUNTs
        self.key = bytes(rng.getrandbits(8) for _ in range(32))
        # 5G: its 5G-GUTI (AMF region, set, pointer; 5G-TMSI), its SUCI's
        # protection scheme (0 null, 1 ECIES profile A)
        self.amf = (0x80, 0x001, 0x01)
        self.tmsi5g = 0xc0ffee51
        self.guti5g_known = True
        self.suci_scheme = 1

    def guti(self):
        return bytes([11, 0xf6]) + bcd_plmn(1, 1) + struct.pack(
            ">HBI", self.mmegi, self.mmec, self.mtmsi)

    def identity(self):
        return self.guti() if self.guti_known else imsi_identity(self.imsi)

    def new_guti(self):
        self.mtmsi = self.rng.getrandbits(32) | 0xc0000000
        self.guti_known = True


UE_CAPABILITY = bytes([2, 0xf0, 0x70])          # EEA0-3, EIA1-3


def attach_request(ue):
    pdn = bytes([0x02, 0x01, 0xd0, 0x11])       # ESM: PDN CONNECTIVITY
    ksi = ue.ksi if ue.guti_known else 7        # (IPv4, initial)
    return (bytes([0x07, 0x41, ksi << 4 | 1]) + ue.identity() +
            UE_CAPABILITY + struct.pack(">H", len(pdn)) + pdn), pdn


def attach_accept(ue, c):
    bearer = bytes([0x52, 0x01, 0xc1, 1, 9, 9, 8]) + b"internet" + \
        bytes([5, 1, 10, 0, 0, 2])              # ESM: ACTIVATE DEFAULT EPS
    tai = bytes([6, 0]) + bcd_plmn(c["mcc"], c["mnc"]) + \
        struct.pack(">H", c["tac"])             # BEARER CONTEXT REQUEST
    ue.new_guti()
    return (bytes([0x07, 0x42, 0x01, 0x49]) + tai +
            struct.pack(">H", len(bearer)) + bearer + b"\x50" + ue.guti()), \
        bearer


def attach_complete():
    accept = bytes([0x52, 0x00, 0xc2])          # ESM: ... ACCEPT
    return bytes([0x07, 0x43]) + struct.pack(">H", len(accept)) + accept, \
        accept


def attach_reject(cause):
    return bytes([0x07, 0x44, cause])


def identity_request(kind=1):
    """(its type: 1 IMSI, 2 IMEI, 3 IMEISV)"""
    return bytes([0x07, 0x55, kind])


def identity_response(ue, kind=1):
    """(the modem's IMEI, or IMEISV: the model's, its software version 01)"""
    digits = {1: ue.imsi, 2: "866758040612340", 3: "8667580406123401"}[kind]
    return bytes([0x07, 0x56]) + mobile_identity(digits, kind)


def authentication_request(ue):
    rand = bytes(ue.rng.getrandbits(8) for _ in range(16))
    autn = bytes(ue.rng.getrandbits(8) for _ in range(16))
    return bytes([0x07, 0x52, ue.ksi]) + rand + bytes([16]) + autn


def authentication_response(ue):
    return bytes([0x07, 0x53, 8]) + bytes(ue.rng.getrandbits(8)
                                         for _ in range(8))


def security_mode_command_nas(ue, eea, eia):
    return bytes([0x07, 0x5d, eea << 4 | eia, ue.ksi]) + UE_CAPABILITY


def security_mode_complete_nas():
    return bytes([0x07, 0x5e])


def tau_request(ue):
    return bytes([0x07, 0x48, ue.ksi << 4 | 0]) + ue.guti()


def tau_accept(ue, c):
    ue.new_guti()
    tai = bytes([0x54, 6, 0]) + bcd_plmn(c["mcc"], c["mnc"]) + \
        struct.pack(">H", c["tac"])
    return bytes([0x07, 0x49, 0x00, 0x5a, 0x49, 0x50]) + ue.guti() + tai


def tau_reject(cause):
    return bytes([0x07, 0x4b, cause])


def emm_information(name):
    full = bytes([0x80 | 0x00]) + name.encode()  # (GSM default: as 8-bit)
    return bytes([0x07, 0x61, 0x43, len(full)]) + full


def protect(ue, pdu, sht, up):
    """a NAS message as sent: its security header (1 integrity, 2 and
    ciphered, 3 a new context's: SMC, 4 ciphered, a new context's), a MAC,
    the COUNT's low byte, the message (ciphered unless EEA0)"""
    count = ue.ul if up else ue.dl
    body = pdu
    if sht in (2, 4) and ue.secure and ue.secure[0]:
        stream = hashlib.sha256(ue.key + struct.pack(">I?", count, up))
        body = bytes(a ^ b for a, b in zip(pdu, stream.digest() * 8))
    mac = hashlib.sha256(ue.key + bytes([count & 0xff]) + body).digest()[:4]
    if up:
        ue.ul += 1
    else:
        ue.dl += 1
    return bytes([sht << 4 | 7]) + mac + bytes([count & 0xff]) + body


EMM_NAMES = {0x41: "Attach Request", 0x42: "Attach Accept",
             0x43: "Attach Complete", 0x44: "Attach Reject",
             0x45: "Detach Request", 0x48: "TAU Request",
             0x49: "TAU Accept", 0x4b: "TAU Reject",
             0x52: "Authentication Request",
             0x53: "Authentication Response", 0x55: "Identity Request",
             0x56: "Identity Response", 0x5d: "Security Mode Command",
             0x5e: "Security Mode Complete", 0x61: "EMM Information",
             0x62: "Downlink NAS Transport", 0x63: "Uplink NAS Transport",
             0x68: "Downlink Generic NAS Transport",
             0x69: "Uplink Generic NAS Transport"}


# ------------------------------------------------------ NR (5G SA): RRC (UPER)

# NR's cells, standalone (a 5GC behind them): the home network's gNB beside
# HOME (band n78), a stranger's: the home network's PLMN, a TAC of its own,
# loud
NR_HOME = {"mcc": 1, "mnc": 1, "tac": 10783, "nci": 0x01a2b0301,
           "pci": 501, "nr_arfcn": 636666, "rsrp": -82,
           "name": "FlipperOneEmu"}
NR_FAKE = {"mcc": 1, "mnc": 1, "tac": 4243, "nci": 0x000000a01,
           "pci": 77, "nr_arfcn": 632628, "rsrp": -55,
           "name": "FlipperOneEmu"}

LOG_NR_RRC = 0xB821
LOG_NR_ML1_MEAS = 0xB97F
MM5G_IN, MM5G_OUT = 0xB80A, 0xB80B

# 0xB821's version 0x1a: its PDU numbers (channels), as SCAT has them
NR_RRC_VERSION = 0x1a
NR_BCCH_BCH, NR_BCCH_DL_SCH, NR_DL_CCCH, NR_DL_DCCH, NR_PCCH, \
    NR_UL_CCCH, NR_UL_DCCH = 1, 2, 3, 4, 6, 7, 9
NR_CHANNEL = {NR_BCCH_BCH: "BCCH-BCH", NR_BCCH_DL_SCH: "BCCH-DL-SCH",
              NR_DL_CCCH: "DL-CCCH", NR_DL_DCCH: "DL-DCCH",
              NR_PCCH: "PCCH", NR_UL_CCCH: "UL-CCCH",
              NR_UL_DCCH: "UL-DCCH"}


def nr_ml1_meas(c):
    """NR ML1's measurement database update (0xB97F, version 2.9, as SCAT's
    parse_nr_ml1_meas_db_update reads it): one layer, its NR-ARFCN, its
    serving cell's PCI and RSRP (two receive chains', the second 2 dB down),
    the cell in its list with its RSRP and RSRQ; each in Q7: -(256 -
    integer) + fraction / 128"""
    def q7(dbm):
        return round((dbm + 256) * 128) & 0x7fff
    rsrp, rsrq = c["rsrp"], c.get("rsrq", -11)
    return struct.pack("<HH", 9, 2) + \
        struct.pack("<IBBHII", 0, 1, 2, 0, 0, 0) + \
        struct.pack("<IBBHB3sIIHHH2sHH", c["nr_arfcn"], 1, 0, c["pci"], 0,
                    bytes(3), q7(rsrp), q7(rsrp - 2), 0xffff, 0xffff, 0,
                    bytes(2), 0, 0) + \
        struct.pack("<HHB3sII", c["pci"], 0, 0, bytes(3), q7(rsrp), q7(rsrq))


def nr_mib(sfn):
    """BCCH-BCH's MIB: 30 kHz, CORESET#0 12, its frame number's 6 MSBs"""
    b = Bits()
    b.choice(0, 2)                              # mib
    b.put(sfn >> 4 & 0x3f, 6)                   # systemFrameNumber
    b.enum(1, 2)                                # scs30or120
    b.int(0, 0, 15)                             # ssb-SubcarrierOffset
    b.enum(0, 2)                                # dmrs-TypeA-Position pos2
    b.int(12, 0, 15).int(0, 0, 15)              # pdcch-ConfigSIB1
    b.enum(1, 2)                                # notBarred
    b.enum(0, 2)                                # intraFreqReselection
    b.put(0, 1)                                 # spare
    return b.bytes()


def nr_sib1(c, scheduled=True):
    """BCCH-DL-SCH's SIB1: the cell's PLMN, TAC, NR cell identity; a real
    gNB's schedules SIB2, SIB3 and SIB4 (a stranger's, none)"""
    b = Bits()
    b.choice(0, 2).choice(1, 2)                 # c1, systemInformationBlockType1
    b.bool(True).bool(False).bool(scheduled)    # cellSelectionInfo, (no
    b.put(0, 8)                                 # connEstFailureControl),
                                                # si-SchedulingInfo; the rest no
    b.put(0, 4).int(-64, -70, -22)              # cellSelectionInfo: q-RxLevMin
    b.put(0, 1).bool(False)                     # cellAccessRelatedInfo (ext)
    b.int(1, 1, 12)                             # one PLMN-IdentityInfo:
    b.put(0, 1).bool(True).bool(False)          # (ext; its TAC, no RANAC)
    b.int(1, 1, 12)                             # one PLMN
    plmn_identity(b, c)
    b.put(c["tac"], 24)
    b.put(c["nci"], 36)
    b.enum(1, 2)                                # notReserved
    if scheduled:
        b.put(0, 1).put(0, 3)                   # SI-SchedulingInfo (ext)
        b.int(1, 1, 32)                         # one SI message:
        b.enum(0, 2).enum(2, 7)                 # broadcasting, rf32
        b.int(3, 1, 32)                         # SIB2, SIB3, SIB4
        for sib in (0, 1, 2):
            b.put(0b10, 2).enum(sib, 16, ext=True).int(0, 0, 31)
        b.enum(3, 9)                            # si-WindowLength s40
    return b.bytes()


def nr_system_information(*sibs):
    """BCCH-DL-SCH's SystemInformation: its SIBs, each (its index among
    sib2 to sib9, its encoder)"""
    b = Bits()
    b.choice(0, 2).choice(0, 2)                 # c1, systemInformation
    b.choice(0, 2)                              # its IEs
    b.put(0, 2)                                 # (no extensions)
    b.int(len(sibs), 1, 32)
    for index, enc in sibs:
        b.choice(index, 8, ext=True)
        enc(b)
    return b.bytes()


def nr_sib2(priority=7):
    """SIB2: reselection from this cell, its own frequency's priority"""
    def enc(b):
        b.put(0, 1)                             # (ext)
        b.put(0, 1).put(0, 4).enum(4, 16)      # cellReselectionInfoCommon: dB4
        b.put(0, 1).put(0, 4)                   # cellReselectionServingFreqInfo:
        b.int(2, 0, 31).int(priority, 0, 7)     # threshServingLowP, priority
        b.put(0, 1).put(0, 9)                   # intraFreqCellReselectionInfo:
        b.int(-64, -70, -22).int(10, 0, 31)     # q-RxLevMin, s-IntraSearchP,
        b.int(1, 0, 7).bool(False)              # t-ReselectionNR, deriveSSB...
    return 0, enc


def nr_sib5(earfcn, priority):
    """SIB5: an E-UTRA carrier to reselect to, and its priority"""
    def enc(b):
        b.put(0, 1).put(0b100, 3)               # (ext; its carriers alone)
        b.int(1, 1, 8)
        b.put(0b000100, 6)                      # (its priority alone)
        b.int(earfcn, 0, 262143)
        b.enum(3, 6).bool(False)                # mbw50; no antenna port 1
        b.int(priority, 0, 7)
        b.int(4, 0, 31).int(2, 0, 31)           # threshX-High, threshX-Low
        b.int(-64, -70, -22).int(-20, -34, -3).int(23, -30, 33)
        b.int(1, 0, 7)                          # t-ReselectionEUTRA
    return 3, enc


def nr_setup_request(rng, s_tmsi=None, cause=3):
    """UL-CCCH's RRCSetupRequest: by the 5G-S-TMSI's 39 LSBs, or a random
    value; mo-Signalling"""
    b = Bits()
    b.choice(0, 2).choice(0, 4)                 # c1, rrcSetupRequest
    if s_tmsi is None:
        b.choice(1, 2).put(rng.getrandbits(39), 39)
    else:
        b.choice(0, 2).put(s_tmsi & (1 << 39) - 1, 39)
    b.enum(cause, 16)
    b.put(0, 1)                                 # spare
    return b.bytes()


def nr_setup(tid=0):
    """DL-CCCH's RRCSetup: SRB1, a master cell group (its ID alone)"""
    b = Bits()
    b.choice(0, 2).choice(1, 4)                 # c1, rrcSetup
    b.int(tid, 0, 3).choice(0, 2)
    b.put(0, 2)                                 # (no extensions)
    b.put(0, 1).put(0b10000, 5)                 # radioBearerConfig: SRBs
    b.int(1, 1, 2)                              # one: SRB1
    b.put(0, 1).put(0, 3).int(1, 1, 3)
    b.octets(Bits().put(0, 1).put(0, 7).int(0, 0, 3).bytes())
    return b.bytes()


def nr_dcch(index, body):
    """a DCCH message (either way): c1's message @index"""
    b = Bits()
    b.choice(0, 2).choice(index, 16)
    body(b)
    return b.bytes()


def nr_setup_complete(nas, tid=0):
    def body(b):
        b.int(tid, 0, 3).choice(0, 2)
        b.put(0, 6)                             # (no AMF, GUAMI, S-NSSAIs,
        b.int(1, 1, 12)                         # 5G-S-TMSI, extensions)
        b.octets(nas)                           # dedicatedNAS-Message
    return nr_dcch(2, body)


def nr_ul_information(nas):
    def body(b):
        b.choice(0, 2).put(0b100, 3)
        b.octets(nas)
    return nr_dcch(7, body)


def nr_security_mode_complete(tid=0):
    def body(b):
        b.int(tid, 0, 3).choice(0, 2).put(0, 2)
    return nr_dcch(5, body)


def nr_dl_information(nas, tid=0):
    def body(b):
        b.int(tid, 0, 3).choice(0, 2).put(0b100, 3)
        b.octets(nas)
    return nr_dcch(5, body)


def nr_security_mode_command(nea, nia, tid=0):
    def body(b):
        b.int(tid, 0, 3).choice(0, 2)
        b.put(0, 2)                             # (no extensions)
        b.put(0, 1)                             # securityConfigSMC (ext)
        b.put(0, 1).bool(True)                  # its algorithms (ext; NIA)
        b.enum(nea, 8, ext=True)
        b.enum(nia, 8, ext=True)
    return nr_dcch(4, body)


def nr_release(redirect=None, tid=0, priorities=None, deprioritise=None):
    """RRCRelease; with a redirect: ("nr", NR-ARFCN) or ("eutra", EARFCN),
    the E-UTRA one to EPC; @priorities, dedicated ones
    (CellReselectionPriorities): {"eutra": [(EARFCN, p)], "nr": [(NR-ARFCN,
    p)], "t320": minutes}; @deprioritise: ("frequency" or "nr", minutes),
    its frequency or all of NR to be ranked lowest for so long"""
    def body(b):
        b.int(tid, 0, 3).choice(0, 2)
        b.bool(redirect is not None).bool(priorities is not None)
        b.bool(False).bool(deprioritise is not None).put(0, 2)
        if redirect and redirect[0] == "nr":
            b.choice(0, 2, ext=True)
            b.put(0, 1).bool(False)             # CarrierInfoNR (ext; smtc)
            b.int(redirect[1], 0, 3279165)
            b.enum(1, 8)                        # kHz30
        elif redirect:
            b.choice(1, 2, ext=True)
            b.bool(True)                        # (its cnType)
            b.int(redirect[1], 0, 262143)
            b.enum(0, 2)                        # epc
        if priorities:
            eutra, nr, t320 = (priorities.get(k) for k in
                               ("eutra", "nr", "t320"))
            b.put(0, 1)                         # (no extension)
            b.bool(eutra is not None).bool(nr is not None)
            b.bool(t320 is not None)
            for freqs, top in ((eutra, 262143), (nr, 3279165)):
                if freqs:
                    b.int(len(freqs), 1, 8)
                    for f, priority in freqs:   # (no sub-priority)
                        b.bool(False).int(f, 0, top).int(priority, 0, 7)
            if t320 is not None:
                b.enum(T320_MINUTES.index(t320), 8)
        if deprioritise:
            kind, minutes = deprioritise
            b.enum(("frequency", "nr").index(kind), 2)
            b.enum((5, 10, 15, 30).index(minutes), 4)
    return nr_dcch(2, body)


# --------------------------------------------------------- NAS (5GS)

UE_SECURITY_5G = bytes([0x2e, 2, 0xf0, 0x70])  # 5G-EA0-3, 5G-IA1-3


def lv_e(value):
    return struct.pack(">H", len(value)) + value


def suci(ue):
    """the SIM's SUCI (5GS mobile identity, TS 24.501 9.11.3.4): its IMSI's
    MSIN in the clear with the null scheme, else concealed (ECIES profile A:
    an ephemeral key, the MSIN ciphered, a tag; fresh each time)"""
    plmn = bcd_plmn(int(ue.imsi[:3]), int(ue.imsi[3:5]))
    msin = ue.imsi[5:]
    if ue.suci_scheme == 0:
        d = [int(x) for x in msin] + ([0xf] if len(msin) % 2 else [])
        out = bytes(d[i + 1] << 4 | d[i] for i in range(0, len(d), 2))
        key_id = 0
    else:
        n = 32 + (len(msin) + 1) // 2 + 8
        out = bytes(ue.rng.getrandbits(8) for _ in range(n))
        key_id = 1
    return lv_e(bytes([0x01]) + plmn + bytes([0xf0, 0xff, ue.suci_scheme,
                                               key_id]) + out)


def guti_5g(ue):
    region, aset, pointer = ue.amf
    return lv_e(bytes([0xf2]) + bcd_plmn(1, 1) + bytes([region]) +
                struct.pack(">HI", aset << 6 | pointer, ue.tmsi5g))


def registration_request(ue, kind=1):
    """REGISTRATION REQUEST: initial (1) or a mobility update (2), by its
    5G-GUTI if it has one, else its SUCI"""
    ngksi = ue.ksi if ue.guti5g_known else 7
    ident = guti_5g(ue) if ue.guti5g_known else suci(ue)
    return bytes([0x7e, 0x00, 0x41, ngksi << 4 | 0x08 | kind]) + ident + \
        UE_SECURITY_5G


def registration_accept(ue):
    ue.tmsi5g = ue.rng.getrandbits(32) | 0xc0000000
    ue.guti5g_known = True
    return bytes([0x7e, 0x00, 0x42, 1, 0x01]) + bytes([0x77]) + guti_5g(ue)


def registration_complete():
    return bytes([0x7e, 0x00, 0x43])


def registration_reject(cause):
    return bytes([0x7e, 0x00, 0x44, cause])


def identity_request_5g(kind=1):
    """IDENTITY REQUEST: 1 SUCI, 3 IMEI, 5 IMEISV"""
    return bytes([0x7e, 0x00, 0x5b, kind])


def identity_response_5g(ue):
    return bytes([0x7e, 0x00, 0x5c]) + suci(ue)


def authentication_request_5g(ue):
    rand = bytes(ue.rng.getrandbits(8) for _ in range(16))
    autn = bytes(ue.rng.getrandbits(8) for _ in range(16))
    return bytes([0x7e, 0x00, 0x56, ue.ksi, 2, 0, 0, 0x21]) + rand + \
        bytes([0x20, 16]) + autn


def authentication_response_5g(ue):
    return bytes([0x7e, 0x00, 0x57, 0x2d, 16]) + \
        bytes(ue.rng.getrandbits(8) for _ in range(16))


def security_mode_command_5g(ue, nea, nia):
    return bytes([0x7e, 0x00, 0x5d, nea << 4 | nia, ue.ksi, 2, 0xf0, 0x70])


def security_mode_complete_5g():
    return bytes([0x7e, 0x00, 0x5e])


def protect_5g(ue, pdu, sht, up):
    """a 5GMM message as sent (TS 24.501 9.1.1): its security header, a MAC,
    the COUNT's low byte, the message (ciphered unless NEA0)"""
    sent = protect(ue, pdu, sht, up)
    return bytes([0x7e, sht]) + sent[1:]


MM5G_NAMES = {0x41: "Registration Request", 0x42: "Registration Accept",
              0x43: "Registration Complete", 0x44: "Registration Reject",
              0x47: "Deregistration Request", 0x4d: "Service Reject",
              0x56: "Authentication Request",
              0x57: "Authentication Response", 0x5b: "Identity Request",
              0x5c: "Identity Response", 0x5d: "Security Mode Command",
              0x5e: "Security Mode Complete", 0x4c: "Service Request",
              0x67: "UL NAS Transport", 0x68: "DL NAS Transport"}


def service_request_5g(ue, kind=2):
    """SERVICE REQUEST (TS 24.501 8.2.16): its ngKSI (bits 4-1, the first
    of its half octets), its service type (0 signalling, 1 data, 2 mobile
    terminated services), its 5G-S-TMSI"""
    region, aset, pointer = ue.amf
    return bytes([0x7e, 0x00, 0x4c, kind << 4 | ue.ksi]) + lv_e(
        bytes([0xf4]) + struct.pack(">HI", aset << 6 | pointer, ue.tmsi5g))


def dl_nas_transport_5g(payload, kind=2, info=None):
    """DL NAS TRANSPORT (TS 24.501 8.2.11): its payload container's type (1
    N1 SM, 2 SMS, 3 LPP...), the container; its additional information
    (IEI 0x24: for LPP, the LMF's routing information) if any"""
    return bytes([0x7e, 0x00, 0x68, kind]) + lv_e(payload) + \
        (bytes([0x24, len(info)]) + info if info else b"")


def ul_nas_transport_5g(payload, kind=2, info=None):
    return bytes([0x7e, 0x00, 0x67, kind]) + lv_e(payload) + \
        (bytes([0x24, len(info)]) + info if info else b"")


def nr_paging(s_tmsis):
    """PCCH's Paging, each record an ng-5G-S-TMSI (48 bits: AMF set,
    pointer, 5G-TMSI)"""
    b = Bits()
    b.choice(0, 2).choice(0, 2)                 # c1: paging
    b.put(0b100, 3)                             # (its pagingRecordList alone)
    b.int(len(s_tmsis), 1, 32)
    for s in s_tmsis:
        b.put(0, 1).put(0, 1)                   # (no extension, accessType)
        b.choice(0, 2, ext=True).put(s, 48)
    return b.bytes()


# ---------------------------------------------------------------- SMS

# the home network's SMS centre; whoever sends the silent SMS (an ordinary
# number, as the systems that send them use); a stranger with an SMS for
# someone; the carrier's SIM OTA server (fictional numbers, +999's)
SMSC = "+99900000100"
PINGER = "+99955501234"
FRIEND = "+99955507788"
OTA_SERVER = "+99900000200"
SLP_NUMBER = "+99900000300"


def sms_digits(number):
    """a number's type ("+": international, else unknown; ISDN's plan) and
    its digits in BCD, two an octet, the first low (TS 24.008 10.5.4.7)"""
    d = [int(x) for x in number.lstrip("+")]
    if len(d) % 2:
        d.append(0xf)
    return bytes([0x91 if number.startswith("+") else 0x81]) + \
        bytes(d[i + 1] << 4 | d[i] for i in range(0, len(d), 2))


# GSM's 7-bit default alphabet and its extension table (TS 23.038 6.2.1)
GSM7 = ("@\u00a3$\u00a5\u00e8\u00e9\u00f9\u00ec\u00f2\u00c7\n\u00d8"
        "\u00f8\r\u00c5\u00e5\u0394_\u03a6\u0393\u039b\u03a9\u03a0"
        "\u03a8\u03a3\u0398\u039e\x1b\u00c6\u00e6\u00df\u00c9 !\"#"
        "\u00a4%&'()*+,-./0123456789:;<=>?\u00a1ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "\u00c4\u00d6\u00d1\u00dc\u00a7\u00bfabcdefghijklmnopqrstuvwxyz"
        "\u00e4\u00f6\u00f1\u00fc\u00e0")
GSM7_EXT = {0x0a: "\f", 0x14: "^", 0x28: "{", 0x29: "}", 0x2f: "\\",
            0x3c: "[", 0x3d: "~", 0x3e: "]", 0x40: "|", 0x65: "\u20ac"}


def gsm7_septets(text):
    """text as the alphabet's septets (the extension table's after ESC; what
    it has not, "?")"""
    ext = {c: k for k, c in GSM7_EXT.items()}
    out = []
    for ch in text:
        if ch in ext:
            out += [0x1b, ext[ch]]
        else:
            out.append(GSM7.find(ch) if ch in GSM7 and ch != "\x1b" else
                       0x3f)
    return out


def gsm7(text):
    """text in GSM's 7-bit default alphabet, packed (TS 23.038 6.1.2.1)"""
    acc = n = 0
    out = bytearray()
    for septet in gsm7_septets(text):
        acc |= septet << n
        n += 7
        while n >= 8:
            out.append(acc & 0xff)
            acc >>= 8
            n -= 8
    if n:
        out.append(acc)
    return bytes(out)


def gsm7_text(ud, septets, skip=0):
    """packed septets as text, the first @skip left out (a header's)"""
    out, ext = [], False
    for i in range(skip, septets):
        o, sh = i * 7 // 8, i * 7 % 8
        if o >= len(ud):
            break
        v = ud[o] >> sh
        if sh > 1 and o + 1 < len(ud):
            v |= ud[o + 1] << (8 - sh)
        v &= 0x7f
        if ext:
            out.append(GSM7_EXT.get(v, GSM7[v]))
            ext = False
        elif v == 0x1b:
            ext = True
        else:
            out.append(GSM7[v])
    return "".join(out)


def sms_deliver(sender, text="", pid=0x00, dcs=0x00, header=b""):
    """SMS-DELIVER (TS 23.040 9.2.2.1) from @sender: its protocol identifier
    (0x00 ordinary, 0x40 Type 0, 0x7F (U)SIM data download), its data coding
    scheme (0x00 7-bit; 0xF6 8-bit data, class 2: the SIM's), its user data:
    @header (a UDH's information elements) if any, then @text (7-bit) or
    bytes (8-bit); sent 2026-11-30 18:00:00 UTC"""
    eight = dcs >> 6 == 0 and dcs & 0x0c == 0x04 or \
        dcs >> 4 == 0xf and dcs & 0x04
    first = 0x04 | (0x40 if header else 0)      # (no more messages; UDHI)
    scts = bytes([0x62, 0x11, 0x03, 0x81, 0x00, 0x00, 0x00])
    if dcs >> 6 == 0 and dcs & 0x0c == 0x08:   # (UCS2)
        text = text.encode("utf-16-be")
        eight = True
    if eight:
        ud = (bytes([len(header)]) + header if header else b"") + text
        udl = len(ud)
    else:
        assert not header
        ud, udl = gsm7(text), len(text)
    return bytes([first, len(sender.lstrip("+"))]) + sms_digits(sender) + \
        bytes([pid, dcs]) + scts + bytes([udl]) + ud


def ota_sms(sender, tar, secured=True, data=b"\xa0\xa4\x00\x00\x02"):
    """an SMS for the SIM card ((U)SIM data download, 8-bit, class 2), its
    user data a command packet (TS 31.115 4.2: its UDH's command packet
    identifier, IEI 0x70), for the SIM's application @tar (3 octets).
    Secured as carriers' are: SPI a cryptographic checksum (8 octets) and
    ciphering, a counter, keys KIc and KID; the data ciphered. Else no
    security at all: SPI 0, no keys, no checksum, @data in the clear"""
    if secured:
        spi, kic, kid, cc = bytes([0x16, 0x21]), 0x15, 0x15, bytes(8)
        data = bytes((b * 37 + 11) & 0xff for b in range(16))
    else:
        spi, kic, kid, cc = bytes([0x00, 0x00]), 0x00, 0x00, b""
    header = spi + bytes([kic, kid]) + tar + bytes(5) + bytes([0]) + cc
    packet = bytes([len(header)]) + header + data
    return sms_deliver(sender, struct.pack(">H", len(packet)) + packet,
                       pid=0x7f, dcs=0xf6, header=bytes([0x70, 0x00]))


# SUPL (OMA's Secure User Plane Location): its client's port (IANA's
# oma-ulp); NotificationType's privacyOverride
SUPL_PORT = 7275
SUPL_PRIVACY_OVERRIDE = 4


def supl_init(pos_method=1, notification=SUPL_PRIVACY_OVERRIDE,
              slp=bytes([10, 0, 0, 42]), session=0x2a2a2a2a):
    """SUPL INIT (OMA's ULP 2.0, UPER): a location server's (SLP's) session,
    its ID and IPv4 address; its positioning method (0 A-GPS SET assisted,
    1 SET based ...); how the user is told (0 not at all, 1 told, 2 and 3
    asked ... 4 privacy override: as for police and emergency services);
    proxy mode. Its length first"""
    b = Bits()
    b.put(0, 16)                                # length (below)
    b.put(2, 8).put(0, 8).put(0, 8)             # version 2.0.0
    b.put(0b01, 2)                              # (no setSessionID) slpSessionID:
    b.put(session, 32)
    b.choice(0, 2, ext=True).choice(0, 2)       # slpId: an IPv4 address
    b.put(int.from_bytes(slp, "big"), 32)
    b.choice(0, 8, ext=True)                    # msSUPLINIT:
    b.put(0, 1).put(0b10000, 5)                 # (of its options, notification)
    b.enum(pos_method, 10, ext=True)
    b.put(0, 1).put(0b00000, 5)                 # notification: its type alone
    b.enum(notification, 5, ext=True)
    b.enum(0, 2)                                # sLPMode: proxy
    pdu = bytearray(b.bytes())
    pdu[0:2] = len(pdu).to_bytes(2, "big")
    return bytes(pdu)


def supl_init_sms(sender, ulp):
    """SMS for the SUPL client: 8-bit data to its port (the UDH's 16-bit
    application port addressing, IEI 0x05)"""
    ports = bytes([0x05, 0x04]) + struct.pack(">HH", SUPL_PORT, SUPL_PORT)
    return sms_deliver(sender, ulp, dcs=0x04, header=ports)


def rp_data_mt(ref, smsc, tpdu):
    """RP-DATA, network to MS (TS 24.011 7.3.1.1): its reference, the SMSC
    (the originator), no destination, the TPDU"""
    oa = sms_digits(smsc)
    return bytes([0x01, ref, len(oa)]) + oa + bytes([0, len(tpdu)]) + tpdu


def rp_ack(ref):
    """RP-ACK, MS to network"""
    return bytes([0x02, ref])


def rp_data_mo(ref, smsc, tpdu):
    """RP-DATA, MS to network (TS 24.011 7.3.1.2): its reference, no
    originator, the SMSC (the destination), the TPDU"""
    da = sms_digits(smsc)
    return bytes([0x00, ref, 0, len(da)]) + da + bytes([len(tpdu)]) + tpdu


def rp_ack_n(ref):
    """RP-ACK, network to MS"""
    return bytes([0x03, ref])


def submit_info(tpdu):
    """an SMS-SUBMIT's (TS 23.040 9.2.2.2) destination, TP-MR, DCS, its
    user data (its length, its octets, whether a header leads them) and
    its text; None if it is none"""
    if len(tpdu) < 7 or tpdu[0] & 3 != 1:
        return None
    vpf = tpdu[0] >> 3 & 3
    n = 4 + (tpdu[2] + 1) // 2
    digits = "".join(f"{b & 0xf:x}{b >> 4:x}" for b in tpdu[4:n])
    da = ("+" if tpdu[3] & 0x70 == 0x10 else "") + \
        digits[:tpdu[2]].replace("f", "")
    pid, dcs = tpdu[n], tpdu[n + 1]
    n += 2 + (0, 7, 1, 7)[vpf]
    udl, ud = tpdu[n], tpdu[n + 1:]
    udhi = bool(tpdu[0] & 0x40)
    head = ud[0] + 1 if udhi and ud else 0
    if dcs >> 6 == 0 and dcs & 0x0c == 0x08 or dcs >> 4 == 0xe:
        text = ud[head:udl].decode("utf-16-be", "replace")
    elif dcs >> 6 == 0 and dcs & 0x0c == 0x04 or \
            dcs >> 4 == 0xf and dcs & 0x04:
        text = ud[head:udl].hex()
    else:
        text = gsm7_text(ud, udl, (head * 8 + 6) // 7)
    return {"da": da, "mr": tpdu[1], "pid": pid, "dcs": dcs, "udl": udl,
            "ud": ud, "udhi": udhi, "text": text}


def deliver_echo(info, sender):
    """an SMS-DELIVER from @sender with an SMS-SUBMIT's user data, as it
    was (its DCS, its header if any): the submit's echo"""
    first = 0x04 | (0x40 if info["udhi"] else 0)
    scts = bytes([0x62, 0x11, 0x03, 0x81, 0x00, 0x00, 0x00])
    return bytes([first, len(sender.lstrip("+"))]) + sms_digits(sender) + \
        bytes([0, info["dcs"]]) + scts + bytes([info["udl"]]) + info["ud"]


def cp_data(rpdu, up=False, ti=0):
    """CP-DATA (TS 24.011 7.2.1): an RP message; its transaction (the
    network's, for an SMS to the modem: flagged as the other side's when
    the modem sends)"""
    return bytes([(0x80 if up else 0) | ti << 4 | 0x09, 0x01,
                  len(rpdu)]) + rpdu


def cp_ack(up=False, ti=0):
    return bytes([(0x80 if up else 0) | ti << 4 | 0x09, 0x04])


def cp_what(cp):
    """what a CP message carries, as the log says it"""
    if cp[1] == 0x04:
        return "CP-ACK"
    rp = cp[3:]
    if cp[1] == 0x01 and rp[0] & 7 == 0:
        return "CP-DATA: RP-DATA: SMS-SUBMIT"
    if cp[1] != 0x01 or rp[0] & 7 != 1:
        return "CP-DATA: RP-ACK" if rp[0] & 7 in (2, 3) else \
            f"CP {cp[1]:#x}"
    tpdu = rp[5 + rp[2]:]
    pid = tpdu[3 + (tpdu[1] + 1) // 2]
    kind = {0x40: ", Type 0", 0x7f: ", SIM data download"}.get(pid, "")
    ud = tpdu[3 + (tpdu[1] + 1) // 2 + 2 + 7 + 1:]
    if tpdu[0] & 0x40 and bytes([0x05, 0x04]) + SUPL_PORT.to_bytes(2, "big") \
            in ud[1:1 + ud[0]]:
        kind = ", SUPL INIT"
    return f"CP-DATA: RP-DATA: SMS-DELIVER{kind}"


def dl_nas_transport(cp):
    """DOWNLINK NAS TRANSPORT (TS 24.301 8.2.12): a CP message"""
    return bytes([0x07, 0x62, len(cp)]) + cp


def ul_nas_transport(cp):
    return bytes([0x07, 0x63, len(cp)]) + cp


def service_request(ue):
    """SERVICE REQUEST (TS 24.301 8.2.25): its own security header (12),
    the KSI and the COUNT's 5 LSBs, a short MAC"""
    seq = ue.ul & 0x1f
    mac = hashlib.sha256(ue.key + bytes([seq])).digest()[:2]
    ue.ul += 1
    return bytes([0xc7, (ue.ksi & 7) << 5 | seq]) + mac


# ---------------------------------------------------------------- LPP

LPP_SERVER, LPP_DEVICE = 0, 1                   # its transactions' initiators
LPP_BODIES = ("RequestCapabilities", "ProvideCapabilities",
              "RequestAssistanceData", "ProvideAssistanceData",
              "RequestLocationInformation", "ProvideLocationInformation",
              "Abort", "Error")
# the location server's routing identifier, which the NAS transport carries
# with its messages and the modem's answers carry back
LPP_ROUTING = bytes([0x00, 0x00, 0x00, 0x2a])
# reportingInterval's (s): none, then 0.25 to 64
LPP_INTERVALS = (None, 0.25, 0.5, 1, 2, 4, 8, 16, 32, 64)


def lpp(body, transaction, end=False, initiator=LPP_SERVER):
    """an LPP-Message (TS 37.355 6.2): its transaction (its initiator, its
    number), whether this one ends it, its body (@body writes
    LPP-MessageBody's c1 choice and the message); no sequence number or
    acknowledgement (as over NAS, which is reliable)"""
    b = Bits()
    b.put(0b1001, 4)                            # transactionID, body
    b.put(0, 1).enum(initiator, 2, ext=True).int(transaction, 0, 255)
    b.bool(end)
    b.choice(0, 2)                              # c1
    body(b)
    return b.bytes()


def lpp_what(container):
    """an LPP-Message's body, as the log says it (as lpp() writes them)"""
    v = int.from_bytes(container[:3], "big")
    return LPP_BODIES[v >> 3 & 0xf] if v >> 20 == 0b1001 else "LPP"


def lpp_request_capabilities(b):
    """RequestCapabilities: A-GNSS's (the GNSS and assistance data it
    supports)"""
    b.choice(0, 16).choice(0, 2).choice(0, 4)   # its r9
    b.put(0, 1).put(0b01000, 5)                 # a-gnss-RequestCapabilities:
    b.put(0, 1).bool(True).bool(True).bool(False)


def lpp_provide_capabilities(b):
    """ProvideCapabilities: A-GNSS's, the shapes of location it gives (a
    point with a circle of uncertainty, or with its altitude)"""
    b.choice(1, 16).choice(0, 2).choice(0, 4)
    b.put(0, 1).put(0b01000, 5)                 # a-gnss-ProvideCapabilities:
    b.put(0, 1).put(0b0010, 4)                  # its locationCoordinateTypes
    b.put(0, 1)
    for shape in (False, True, False, False, True, False, False):
        b.bool(shape)


def lpp_request_location(every=None):
    """RequestLocationInformation: a location estimate required, by A-GNSS
    (GPS, Galileo, GLONASS, BeiDou); every @every seconds without end if
    given (periodicalReporting), else once"""
    def body(b):
        b.choice(4, 16).choice(0, 2).choice(0, 4)
        b.put(0, 1).put(0b11000, 5)             # common IEs, a-gnss's
        b.put(0, 1).put(0b0100000 if every else 0, 7)
        b.enum(0, 4, ext=True)                  # locationEstimateRequired
        if every:
            b.put(0, 1)                         # (reportingAmount: infinity)
            b.enum(LPP_INTERVALS.index(every), 10)
        b.put(0, 1).put(0, 1).put(0, 1)         # (A-GNSS's, its instructions'
        b.int(6, 1, 16).put(0b100111, 6)        # and gnss-Methods' extensions)
        b.put(0b0000, 4)                        # (no fine time, ADR...)
    return body


def lpp_provide_location(lat, lon, k=7):
    """ProvideLocationInformation: a location estimate, a point with a
    circle of uncertainty (TS 23.032: its radius 10 (1.1^k - 1) m, 9.5 m
    for k 7)"""
    def body(b):
        b.choice(5, 16).choice(0, 2).choice(0, 4)
        b.put(0, 1).put(0b10000, 5)             # common IEs alone:
        b.put(0, 1).put(0b100, 3)               # its locationEstimate,
        b.choice(1, 7, ext=True)                # ellipsoidPointWithUncertaintyCircle
        b.enum(0 if lat >= 0 else 1, 2)
        b.int(min(int(abs(lat) * (1 << 23) // 90), (1 << 23) - 1), 0,
              (1 << 23) - 1)
        b.int(int(lon * (1 << 24) // 360), -(1 << 23), (1 << 23) - 1)
        b.int(k, 0, 127)
    return body


def dl_generic_transport(container, kind=1, info=LPP_ROUTING):
    """DOWNLINK GENERIC NAS TRANSPORT (TS 24.301 8.2.31): its container's
    type (1 LPP, 2 location services), the container, its additional
    information (the location server's routing identifier)"""
    return bytes([0x07, 0x68, kind]) + lv_e(container) + \
        bytes([0x65, len(info)]) + info


def ul_generic_transport(container, kind=1, info=LPP_ROUTING):
    return bytes([0x07, 0x69, kind]) + lv_e(container) + \
        bytes([0x65, len(info)]) + info


# ---------------------------------------------------------------- the air

class Air:
    """the device's cell-air.sock; or, with @qmdl, a QMDL file of the log
    packets (DIAG's frames, as the model would send them)"""

    def __init__(self, path=None, qmdl=None):
        self.qmdl = open(qmdl, "wb") if qmdl else None
        self.modem = {"imsi": "001010123456789"}
        self.sent = []                          # (the modem's SMS, as sent)
        self.logging = bool(qmdl)
        self.masks = 0                  # the times that changed
        self.buf = b""
        self.s = None
        if path:
            self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.s.connect(str(path))
            self.poll(3)

    def poll(self, timeout=0.0):
        """the model's lines: its identities, whether DIAG logs"""
        end = time.monotonic() + timeout
        while self.s:
            r, _, _ = select.select([self.s], [], [],
                                    max(0, end - time.monotonic()))
            if not r:
                return
            data = self.s.recv(4096)
            if not data:
                sys.exit("cell_air: the modem's side has gone")
            self.buf += data
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                if "modem" in msg:
                    self.modem.update(msg["modem"])
                    self.logging = bool(msg["modem"].get("logging"))
                if "diag" in msg:
                    self.logging = bool(msg["diag"].get("logging"))
                    self.masks += 1
                if "sms" in msg:
                    self.sent.append(msg["sms"])
            if "modem" in self.modem and time.monotonic() >= end:
                return

    def wait_logging(self):
        """until a DIAG client has its logs on. It sets them one equipment
        ID's after another's (LTE's last): until two seconds without more"""
        seen = -1
        while not self.logging or seen != self.masks:
            seen = self.masks
            self.poll(2)

    def send(self, msg):
        if self.s:
            self.s.sendall((json.dumps(msg) + "\n").encode())
            self.poll()

    def log(self, code, body):
        if self.qmdl:
            self.qmdl.write(diag_frame(log_packet(code, body)))
        self.send({"log": {"code": code, "body": body.hex()}})

    def cell(self, c):
        self.send({"cell": c})

    def gnss(self, lat, lon):
        self.send({"gnss": {"lat": lat, "lon": lon}})

    def close(self):
        if self.qmdl:
            self.qmdl.close()
        if self.s:
            self.s.close()


def crc_x25(data):
    c = 0xffff
    for byte in data:
        c ^= byte
        for _ in range(8):
            c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    return c ^ 0xffff


def diag_frame(payload):
    """a DIAG frame: the payload, its CRC-16/X-25, escaped, 0x7E"""
    raw = payload + struct.pack("<H", crc_x25(payload))
    return raw.replace(b"\x7d", b"\x7d\x5d").replace(b"\x7e", b"\x7d\x5e") + \
        b"\x7e"


def diag_time():
    us = int(time.time() * 1e6) - (315964800 - 18) * 1000000
    return (us // 1250) << 16 | (us % 1250) * 40960 // 1000


def log_packet(code, body):
    return struct.pack("<BBHHHQ", 0x10, 0, 12 + len(body), 12 + len(body),
                       code, diag_time()) + body


class Play:
    """a scenario's state: the air, the cell, the modem's side, the time"""

    def __init__(self, air, quiet=False, fast=False):
        self.air = air
        self.rng = random.Random(1)
        self.ue = UE(air.modem.get("imsi", "001010123456789"), self.rng)
        self.c = dict(HOME)
        self.quiet = quiet
        self.fast = fast
        self.clock = 0.0                        # (the scenario's own: what
        self.connected = False                  # its steps took, played or
                                                # not, so its bytes the same)

    def say(self, line):
        if not self.quiet:
            print(f"{self.clock:7.2f}  {line}", flush=True)

    def wait(self, s):
        self.clock += s
        if not self.fast:
            end = time.monotonic() + s
            while time.monotonic() < end:
                self.air.poll(min(0.2, max(0, end - time.monotonic())))

    def sfn(self):
        """the radio's frame and subframe, by the scenario's clock"""
        ms = int(self.clock * 1000)
        return ms // 10 % 1024, ms % 10

    # RRC: a message on a channel, as 0xB0C0 logs it (version 26)
    def rrc(self, channel, pdu, what):
        sfn, sub = self.sfn()
        bearer = 1 if channel in (DL_DCCH, UL_DCCH) else 0
        body = struct.pack("<BBBBBBHIHBIH", RRC_VERSION, 15, 0x70, 15, 0x70,
                           bearer, self.c["pci"], self.c["earfcn"],
                           sfn << 4 | sub, channel, 0, len(pdu)) + pdu
        self.air.log(LOG_LTE_RRC, body)
        self.say(f"RRC {CHANNEL[channel]:11} {what}")
        self.wait(0.03)

    def nas_log(self, code, pdu):
        self.air.log(code, bytes([1, 9, 5, 0]) + pdu)

    # NAS: an EMM message, plain in its log, as sent (protected once NAS
    # security is on) in its RRC message and its own log; an ESM message
    # inside, logged too
    def nas(self, up, pdu, esm=None, sht=None, rrc=None,
            label="RRCConnectionSetupComplete"):
        if sht is None:
            sht = 2 if self.ue.secure else 0
        sent = protect(self.ue, pdu, sht, up) if sht else pdu
        what = EMM_NAMES.get(pdu[1], hex(pdu[1]))
        if pdu[0] >> 4 == 12:                   # (its own header: no type)
            what = "Service Request"
        elif pdu[1] in (0x44, 0x4b):
            what += f" (cause #{pdu[2]})"
        elif pdu[1] == 0x55:
            what += {1: " (IMSI)", 2: " (IMEI)", 3: " (IMEISV)"}.get(
                pdu[2] & 7, "")
        elif pdu[1] == 0x5d:
            what += f" (EEA{pdu[2] >> 4 & 7}, EIA{pdu[2] & 7})"
        elif pdu[1] in (0x62, 0x63):
            what += f" ({cp_what(pdu[3:])})"
        elif pdu[1] in (0x68, 0x69) and pdu[2] == 1:
            what += f" (LPP: {lpp_what(pdu[5:])})"
        if rrc is None:
            rrc = ul_information(sent) if up else dl_information(sent)
            label = "ulInformationTransfer" if up else \
                "dlInformationTransfer"
        self.rrc(UL_DCCH if up else DL_DCCH, rrc, label)
        self.nas_log(EMM_OUT if up else EMM_IN, pdu)
        if sht:
            self.nas_log(EMM_SEC_OUT if up else EMM_SEC_IN, sent)
        if esm:
            self.nas_log(ESM_OUT if up else ESM_IN, esm)
        self.say(f"NAS {'UL' if up else 'DL'}  {what}"
                 f"{' [protected]' if sht else ''}")
        self.wait(0.05)

    # the device elsewhere: its GNSS receiver's fix there; then a wait for
    # ModemManager, which reads the receiver's NMEA every 30 s
    def go(self, where, name):
        self.air.gnss(*where)
        self.say(f"GNSS  {where[0]:.5f}, {where[1]:.5f} ({name})")
        self.wait(40)

    # the modem on a cell: its QMI and AT answers moved there; its MIB,
    # SIB1 and SI messages heard as it camps
    def camp(self, c, sched=SCHED_FULL, sibs=None, note=""):
        self.c = dict(c)
        # (its NR leg, if it has one: the home gNB's signal, as the model
        # starts with it, not an NR cell's camped on before)
        leg = {"nr_rsrp": NR_HOME["rsrp"], "nr_rsrq": -10, "nr_snr": 15} \
            if c["nr_arfcn"] else {}
        self.air.cell(dict(self.c, rat="lte", **leg))
        self.say(f"cell  PLMN {c['mcc']:03d}-{c['mnc']:02d} TAC {c['tac']} "
                 f"ECI {c['eci']:07x} PCI {c['pci']} EARFCN {c['earfcn']} "
                 f"(band {lte_band(c['earfcn'])}) RSRP {c['rsrp']}{note}")
        self.rrc(BCCH_BCH, mib(self.sfn()[0]), "MasterInformationBlock")
        self.rrc(BCCH_DL_SCH, sib1(self.c, sched),
                 f"SystemInformationBlockType1 ({len(sched)} SI messages)")
        for s in [system_information(sib3())] if sibs is None else sibs:
            self.rrc(BCCH_DL_SCH, s, "SystemInformation")
        self.air.log(LOG_LTE_ML1_SERVING, ml1_serving(self.c))
        self.say(f"ML1 serving cell: RSRP {self.c['rsrp']} dBm")
        self.wait(0.5)

    def connect(self, cause=3, by_tmsi=True):
        s_tmsi = (self.ue.mmec, self.ue.mtmsi) if by_tmsi and \
            self.ue.guti_known else None
        self.rrc(UL_CCCH, connection_request(self.rng, s_tmsi, cause),
                 "RRCConnectionRequest")
        self.rrc(DL_CCCH, connection_setup(), "RRCConnectionSetup")
        self.connected = True

    def first(self, pdu, esm=None, sht=0):
        """the connection's first NAS message, in RRCConnectionSetupComplete"""
        sent = protect(self.ue, pdu, sht, True) if sht else pdu
        if sht:
            self.ue.ul -= 1                     # (protect()'s COUNT again)
        self.nas(True, pdu, esm, sht, rrc=setup_complete(sent))

    def authenticate(self):
        self.nas(False, authentication_request(self.ue))
        self.nas(True, authentication_response(self.ue))

    def secure(self, eea=2, eia=2):
        """NAS security (its SMC), then AS security (RRC's)"""
        self.nas(False, security_mode_command_nas(self.ue, eea, eia), sht=3)
        self.ue.secure = (eea, eia)
        self.nas(True, security_mode_complete_nas(), sht=4)
        self.rrc(DL_DCCH, security_mode_command(eea, eia),
                 f"SecurityModeCommand (eea{eea}, eia{eia})")
        self.rrc(UL_DCCH, security_mode_complete(), "SecurityModeComplete")

    def release(self, redirect=None, cause=1, idle=None):
        where = f" (to {redirect[0]} {redirect[1]})" if redirect else ""
        if idle:
            where += " (priorities: " + ", ".join(
                f"{kind.upper()} {f} at {p}" for kind in ("eutra", "geran",
                                                         "utra")
                for f, p in idle.get(kind) or []) + \
                f", for {idle.get('t320')} min)"
        self.rrc(DL_DCCH, connection_release(cause, redirect, idle=idle),
                 f"RRCConnectionRelease{where}")
        self.connected = False
        self.ue.secure = None                   # (its AS context gone; NAS's
        self.wait(0.3)                          # kept, but logged plain here)

    def attach(self, eea=2, eia=2):
        """an attach as a network does it: authenticated, secured, a new
        GUTI"""
        self.connect(by_tmsi=False)
        pdu, pdn = attach_request(self.ue)
        self.first(pdu, pdn)
        self.authenticate()
        self.secure(eea, eia)
        accept, bearer = attach_accept(self.ue, self.c)
        self.nas(False, accept, bearer)
        complete, ok = attach_complete()
        self.nas(True, complete, ok)
        self.nas(False, emm_information(self.c["name"]))
        self.wait(1)
        self.release()

    def tau(self):
        """a tracking area update as a network does it: the old GUTI's
        context (integrity), accepted with a new GUTI"""
        self.connect(by_tmsi=True)
        self.first(tau_request(self.ue), sht=1)
        self.ue.secure = (2, 2)
        self.rrc(DL_DCCH, security_mode_command(2, 2),
                 "SecurityModeCommand (eea2, eia2)")
        self.rrc(UL_DCCH, security_mode_complete(), "SecurityModeComplete")
        self.nas(False, tau_accept(self.ue, self.c))
        self.wait(0.5)
        self.release()

    # NR: a message on a channel, as 0xB821 logs it (version 0x1a); the
    # cell's NR-CGI as the firmware gives it (its cell identity, then its
    # PLMN), the SFN and subframe as three bytes
    def nr_rrc(self, pdu_id, pdu, what):
        sfn, sub = self.sfn()
        c = self.nc
        ncgi = c["nci"] << 24 | int.from_bytes(bcd_plmn(c["mcc"], c["mnc"]),
                                               "big")
        bearer = 1 if pdu_id in (NR_DL_DCCH, NR_UL_DCCH) else 0
        body = struct.pack("<IBBBHQI", NR_RRC_VERSION, 16, 0x50, bearer,
                           c["pci"], ncgi, c["nr_arfcn"]) + \
            (sfn << 4 | sub).to_bytes(3, "little") + \
            struct.pack("<BIHBBBB", pdu_id, 0, len(pdu), 0, 0, 0, 0) + pdu
        self.air.log(LOG_NR_RRC, body)
        self.say(f"NR  {NR_CHANNEL[pdu_id]:11} {what}")
        self.wait(0.03)

    # a 5GMM message: plain in its log (0xB80A, 0xB80B: version 1, TS
    # 24.501's 16.5.0), as sent in its RRC message
    def nas5g(self, up, pdu, sht=None, rrc=None, label=None):
        if sht is None:
            sht = 2 if self.ue.secure else 0
        sent = protect_5g(self.ue, pdu, sht, up) if sht else pdu
        what = MM5G_NAMES.get(pdu[2], hex(pdu[2]))
        if pdu[2] in (0x44, 0x4d):
            what += f" (cause #{pdu[3]})"
        elif pdu[2] == 0x5b:
            what += {1: " (SUCI)", 3: " (IMEI)", 5: " (IMEISV)"}.get(
                pdu[3] & 7, "")
        elif pdu[2] == 0x5d:
            what += f" (NEA{pdu[3] >> 4 & 7}, NIA{pdu[3] & 7})"
        elif pdu[2] in (0x67, 0x68) and pdu[3] & 0x0f == 2:
            what += f" (SMS: {cp_what(pdu[6:])})"
        elif pdu[2] in (0x67, 0x68) and pdu[3] & 0x0f == 3:
            what += f" (LPP: {lpp_what(pdu[6:])})"
        elif pdu[2] in (0x41, 0x5c):
            kind = pdu[6 if pdu[2] == 0x41 else 5] & 7
            what += " (5G-GUTI)" if kind == 2 else \
                f" (SUCI, {'null scheme' if self.ue.suci_scheme == 0 else 'concealed'})"
        if rrc is None:
            rrc = nr_ul_information(sent) if up else nr_dl_information(sent)
            label = "ulInformationTransfer" if up else \
                "dlInformationTransfer"
        self.nr_rrc(NR_UL_DCCH if up else NR_DL_DCCH, rrc, label)
        self.air.log(MM5G_OUT if up else MM5G_IN,
                     struct.pack("<I", 1) + bytes([16, 5, 0]) + pdu)
        self.say(f"NAS {'UL' if up else 'DL'}  {what}"
                 f"{' [protected]' if sht else ''}")
        self.wait(0.05)

    # the modem on an NR cell, alone (5G SA): the model's QMI and AT answers
    # its from now; its MIB, SIB1 and SI messages heard as it camps; a real
    # gNB's: SIB2 (NR's priority 7) and SIB5 (E-UTRA's home carrier, priority
    # 5); its measurement of the cell
    def nr_camp(self, c, scheduled=True, sibs=None, note=""):
        self.nc = dict(c)
        self.air.cell({"rat": "nr", "mcc": c["mcc"], "mnc": c["mnc"],
                       "tac": c["tac"], "nci": c["nci"], "pci": c["pci"],
                       "nr_arfcn": c["nr_arfcn"], "nr_rsrp": c["rsrp"],
                       "nr_rsrq": c.get("rsrq", -11),
                       "nr_snr": c.get("snr", 15), "name": c["name"]})
        self.say(f"NR cell  PLMN {c['mcc']:03d}-{c['mnc']:02d} TAC "
                 f"{c['tac']} NCI {c['nci']:09x} PCI {c['pci']} NR-ARFCN "
                 f"{c['nr_arfcn']} RSRP {c['rsrp']}{note}")
        self.nr_rrc(NR_BCCH_BCH, nr_mib(self.sfn()[0]), "MIB")
        self.nr_rrc(NR_BCCH_DL_SCH, nr_sib1(self.nc, scheduled),
                     "SIB1" + ("" if scheduled else " (no other SIBs)"))
        if sibs is None:
            sibs = [nr_system_information(nr_sib2(7),
                                          nr_sib5(HOME["earfcn"], 5))] \
                if scheduled else []
        for s in sibs:
            self.nr_rrc(NR_BCCH_DL_SCH, s, "SystemInformation")
        self.air.log(LOG_NR_ML1_MEAS, nr_ml1_meas(self.nc))
        self.say(f"NR ML1 serving cell: RSRP {self.nc['rsrp']} dBm")
        self.wait(0.5)

    def nr_connect(self, cause=3):
        region, aset, pointer = self.ue.amf
        s_tmsi = (aset << 38 | pointer << 32 | self.ue.tmsi5g) if \
            self.ue.guti5g_known else None
        self.nr_rrc(NR_UL_CCCH, nr_setup_request(self.rng, s_tmsi, cause),
                    "RRCSetupRequest")
        self.nr_rrc(NR_DL_CCCH, nr_setup(), "RRCSetup")

    def nr_first(self, pdu, sht=0):
        sent = protect_5g(self.ue, pdu, sht, True) if sht else pdu
        if sht:
            self.ue.ul -= 1                     # (protect()'s COUNT again)
        self.nas5g(True, pdu, sht=sht, rrc=nr_setup_complete(sent),
                   label="RRCSetupComplete")

    def nr_secure(self, nea=2, nia=2):
        """NAS security (its SMC), then AS security (RRC's)"""
        self.nas5g(False, security_mode_command_5g(self.ue, nea, nia), sht=3)
        self.ue.secure = (nea, nia)
        self.nas5g(True, security_mode_complete_5g(), sht=4)
        self.nr_rrc(NR_DL_DCCH, nr_security_mode_command(nea, nia),
                    f"SecurityModeCommand (nea{nea}, nia{nia})")
        self.nr_rrc(NR_UL_DCCH, nr_security_mode_complete(),
                    "SecurityModeComplete")

    def nr_release(self, redirect=None, priorities=None, deprioritise=None):
        where = f" (to {redirect[0]} {redirect[1]})" if redirect else ""
        if priorities:
            where += " (priorities: " + ", ".join(
                f"{kind.upper()} {f} at {p}" for kind in ("eutra", "nr")
                for f, p in priorities.get(kind) or []) + \
                f", for {priorities.get('t320')} min)"
        if deprioritise:
            where += f" ({deprioritise[0]} deprioritised, " \
                f"{deprioritise[1]} min)"
        self.nr_rrc(NR_DL_DCCH, nr_release(redirect, priorities=priorities,
                                           deprioritise=deprioritise),
                    f"RRCRelease{where}")
        self.ue.secure = None
        self.wait(0.3)

    def wake(self):
        """the idle modem paged by its S-TMSI: its Service Request (mobile
        terminated), AS security"""
        self.rrc(PCCH, paging([("s-tmsi", self.ue.mmec, self.ue.mtmsi)]),
                 "Paging (the modem's S-TMSI)")
        self.connect(cause=2, by_tmsi=True)
        self.first(service_request(self.ue))
        self.ue.secure = (2, 2)
        self.rrc(DL_DCCH, security_mode_command(2, 2),
                 "SecurityModeCommand (eea2, eia2)")
        self.rrc(UL_DCCH, security_mode_complete(), "SecurityModeComplete")

    def nr_wake(self):
        """the same on NR: paged by its 5G-S-TMSI, its Service Request
        (mobile terminated services, integrity protected), AS security"""
        region, aset, pointer = self.ue.amf
        self.nr_rrc(NR_PCCH, nr_paging([aset << 38 | pointer << 32 |
                                        self.ue.tmsi5g]),
                    "Paging (the modem's 5G-S-TMSI)")
        self.nr_connect(cause=2)
        self.nr_first(service_request_5g(self.ue), sht=1)
        self.ue.secure = (2, 2)
        self.nr_rrc(NR_DL_DCCH, nr_security_mode_command(2, 2),
                    "SecurityModeCommand (nea2, nia2)")
        self.nr_rrc(NR_UL_DCCH, nr_security_mode_complete(),
                    "SecurityModeComplete")

    def deliver(self, tpdu):
        """the SMS to the modem itself (its WMS takes it, as the module
        does: stored and told, or thrown away)"""
        self.air.send({"sms": {"smsc": SMSC, "tpdu": tpdu.hex()}})

    def sms(self, tpdu):
        """an SMS for the modem over LTE (SMS over SGs: TS 24.011's CP and RP
        layers in EMM's NAS transport): the idle modem woken; the SMS, its
        acknowledgements (CP's, then RP's); released"""
        self.wake()
        ref = self.rng.getrandbits(8)
        self.nas(False, dl_nas_transport(cp_data(rp_data_mt(ref, SMSC,
                                                           tpdu))))
        self.deliver(tpdu)
        self.nas(True, ul_nas_transport(cp_ack(up=True)))
        self.nas(True, ul_nas_transport(cp_data(rp_ack(ref), up=True)))
        self.nas(False, dl_nas_transport(cp_ack()))
        self.wait(0.5)
        self.release()

    def nr_sms(self, tpdu):
        """the same over 5G (SMS over NAS: 5GMM's NAS transport, its payload
        an SMS): the idle modem woken; the SMS, its acknowledgements;
        released"""
        self.nr_wake()
        ref = self.rng.getrandbits(8)
        self.nas5g(False, dl_nas_transport_5g(cp_data(rp_data_mt(ref, SMSC,
                                                                tpdu))))
        self.deliver(tpdu)
        self.nas5g(True, ul_nas_transport_5g(cp_ack(up=True)))
        self.nas5g(True, ul_nas_transport_5g(cp_data(rp_ack(ref), up=True)))
        self.nas5g(False, dl_nas_transport_5g(cp_ack()))
        self.wait(0.5)
        self.nr_release()

    def sms_mo(self, tpdu, smsc=SMSC):
        """the modem's own SMS over LTE (SMS over SGs): its Service Request
        (mobile originated: mo-Data), AS security; the SMS (RP-DATA to the
        SMSC), the network's CP-ACK and RP-ACK, the modem's CP-ACK
        (the transaction the modem's: its messages unflagged); released"""
        self.connect(cause=4, by_tmsi=True)
        self.first(service_request(self.ue))
        self.ue.secure = (2, 2)
        self.rrc(DL_DCCH, security_mode_command(2, 2),
                 "SecurityModeCommand (eea2, eia2)")
        self.rrc(UL_DCCH, security_mode_complete(), "SecurityModeComplete")
        ref = self.rng.getrandbits(8)
        self.nas(True, ul_nas_transport(cp_data(rp_data_mo(ref, smsc,
                                                           tpdu))))
        self.nas(False, dl_nas_transport(cp_ack(up=True)))
        self.nas(False, dl_nas_transport(cp_data(rp_ack_n(ref), up=True)))
        self.nas(True, ul_nas_transport(cp_ack()))
        self.wait(0.5)
        self.release()

    def nr_sms_mo(self, tpdu, smsc=SMSC):
        """the same on 5G standalone (SMS over NAS): its Service Request
        (signalling; RRC's mo-SMS), integrity protected, AS security"""
        self.nr_connect(cause=7)
        self.nr_first(service_request_5g(self.ue, kind=0), sht=1)
        self.ue.secure = (2, 2)
        self.nr_rrc(NR_DL_DCCH, nr_security_mode_command(2, 2),
                    "SecurityModeCommand (nea2, nia2)")
        self.nr_rrc(NR_UL_DCCH, nr_security_mode_complete(),
                    "SecurityModeComplete")
        ref = self.rng.getrandbits(8)
        self.nas5g(True, ul_nas_transport_5g(cp_data(rp_data_mo(ref, smsc,
                                                                tpdu))))
        self.nas5g(False, dl_nas_transport_5g(cp_ack(up=True)))
        self.nas5g(False, dl_nas_transport_5g(cp_data(rp_ack_n(ref),
                                                      up=True)))
        self.nas5g(True, ul_nas_transport_5g(cp_ack()))
        self.wait(0.5)
        self.nr_release()

    def locate(self, where, every=None, answers=1):
        """a location server's request (LPP in EMM's generic NAS transport,
        through the MME): the idle modem woken, its capabilities asked
        (A-GNSS), then its location, an estimate required, once or every
        @every seconds; its answers (its GNSS fix, @where); released"""
        self.wake()
        t = self.rng.getrandbits(8)
        self.nas(False, dl_generic_transport(lpp(lpp_request_capabilities,
                                                 t)))
        self.nas(True, ul_generic_transport(lpp(lpp_provide_capabilities,
                                                t, end=True)))
        t = (t + 1) & 0xff
        self.nas(False, dl_generic_transport(lpp(lpp_request_location(every),
                                                 t)))
        for i in range(answers):
            if i:
                self.wait(every)
            self.nas(True, ul_generic_transport(lpp(
                lpp_provide_location(*where), t, end=not every)))
        self.wait(0.5)
        self.release()

    def nr_locate(self, where, every=None, answers=1):
        """the same over 5G (LPP in 5GMM's NAS transport, payload type LPP,
        from an LMF through the AMF)"""
        self.nr_wake()
        t = self.rng.getrandbits(8)

        def nas(up, message):
            send = ul_nas_transport_5g if up else dl_nas_transport_5g
            self.nas5g(up, send(message, kind=3, info=LPP_ROUTING))
        nas(False, lpp(lpp_request_capabilities, t))
        nas(True, lpp(lpp_provide_capabilities, t, end=True))
        t = (t + 1) & 0xff
        nas(False, lpp(lpp_request_location(every), t))
        for i in range(answers):
            if i:
                self.wait(every)
            nas(True, lpp(lpp_provide_location(*where), t, end=not every))
        self.wait(0.5)
        self.nr_release()

    def nr_register(self, nea=2, nia=2):
        """a registration as a 5G core does it: authenticated, secured, a
        new 5G-GUTI"""
        self.nr_connect()
        self.nr_first(registration_request(self.ue))
        self.nas5g(False, authentication_request_5g(self.ue))
        self.nas5g(True, authentication_response_5g(self.ue))
        self.nr_secure(nea, nia)
        self.nas5g(False, registration_accept(self.ue))
        self.nas5g(True, registration_complete())
        self.wait(1)
        self.nr_release()


# -------------------------------------------------------------- scenarios

def sc_attach(p):
    """the modem attaches on its home network's cell: authenticated, NAS and
    AS security EEA2/EIA2, a new GUTI; released"""
    p.camp(HOME)
    p.attach()


def sc_commute(p):
    """along a street: five cells, three tracking areas, a TAU in each new
    one (the old GUTI's context, accepted); paging for others meanwhile"""
    p.camp(HOME)
    for c in STREET:
        p.wait(2)
        new_ta = c["tac"] != p.c["tac"]
        p.camp(c)
        p.rrc(PCCH, paging([("s-tmsi", 0x02, 0xd00d0000 | c["pci"])]),
              "Paging (someone else's S-TMSI)")
        if new_ta:
            p.tau()


def sc_identity(p):
    """an IMSI asked for as networks ask: an attach by an old GUTI the
    network cannot resolve, its Identity Request, then authentication and
    security as usual"""
    p.camp(HOME)
    p.connect(by_tmsi=False)
    pdu, pdn = attach_request(p.ue)
    p.first(pdu, pdn)
    p.nas(False, identity_request(1))
    p.nas(True, identity_response(p.ue))
    p.authenticate()
    p.secure()
    accept, bearer = attach_accept(p.ue, p.c)
    p.nas(False, accept, bearer)
    complete, ok = attach_complete()
    p.nas(True, complete, ok)
    p.wait(1)
    p.release()


def sc_catcher(p):
    """an LTE IMSI catcher (as srsRAN-based ones are): a loud cell with the
    home network's PLMN and a TAC of its own, its SIB1 scheduling SIB2
    alone; the modem's TAU there, an Identity Request for its IMSI before
    any authentication, its answer, a TAU Reject (#15), the release; back
    on the home network, a TAU"""
    p.camp(HOME)
    p.wait(2)
    sc_catcher_tail(p)


def sc_catcher_tail(p):
    """the catcher's own part: from the modem's camping on its cell"""
    sc_catcher_tail_on(p, FAKE)


def sc_catcher_tail_on(p, fake):
    p.camp(fake, sched=SCHED_SIB2_ONLY, sibs=[], note=" (a stranger, loud)")
    p.connect(by_tmsi=True)
    p.first(tau_request(p.ue), sht=1)
    p.nas(False, identity_request(1))
    p.nas(True, identity_response(p.ue))
    p.nas(False, tau_reject(15))
    p.release()
    p.wait(3)
    p.camp(HOME)
    p.tau()


def sc_reject_flood(p):
    """a catcher that takes IMSIs by rejecting (as Marlin saw one do): the
    modem's TAU rejected unprotected with #9 (its identity "cannot be
    derived"), so it drops its GUTI and attaches by IMSI, unasked; each
    attach rejected (#15, then #12), five times"""
    p.camp(HOME)
    p.wait(2)
    p.camp(FAKE, sched=SCHED_SIB2_ONLY, sibs=[], note=" (a stranger, loud)")
    p.connect(by_tmsi=True)
    p.first(tau_request(p.ue), sht=1)
    p.nas(False, tau_reject(9))
    p.ue.guti_known = False
    p.release()
    for i in range(5):
        p.wait(1.5)
        p.connect(by_tmsi=False)
        pdu, pdn = attach_request(p.ue)
        p.first(pdu, pdn)
        p.nas(False, attach_reject(15 if i < 3 else 12))
        p.release()
    p.wait(3)
    p.camp(HOME)
    p.attach()


def sc_redirect_2g(p):
    """a downgrade: the catcher's cell releases the modem's connection with
    a redirect to GERAN (DCS 1800, ARFCN 871); this modem has no GSM, so it
    finds its home network's LTE again"""
    p.camp(HOME)
    p.wait(2)
    p.camp(FAKE, sched=SCHED_SIB2_ONLY, sibs=[], note=" (a stranger, loud)")
    p.connect(by_tmsi=True)
    p.first(tau_request(p.ue), sht=1)
    p.release(redirect=("geran", 871))
    p.wait(3)
    p.camp(HOME)
    p.tau()


def sc_redirect_3g(p):
    """the same, the redirect to UTRA FDD (UARFCN 10700, band 1)"""
    p.camp(HOME)
    p.wait(2)
    p.camp(FAKE, sched=SCHED_SIB2_ONLY, sibs=[], note=" (a stranger, loud)")
    p.connect(by_tmsi=True)
    p.first(tau_request(p.ue), sht=1)
    p.release(redirect=("utra-fdd", 10700))
    p.wait(3)
    p.camp(HOME)
    p.tau()


def sc_sib_priority(p):
    """a downgrade by broadcast: a cell whose SIB3 gives its own frequency
    priority 2 and whose SIB7 gives GERAN's priority 7"""
    p.camp(HOME)
    p.wait(2)
    p.camp(FAKE, sched=((1, ()), (2, (SIB3,)), (3, (SIB7,))),
           sibs=[system_information(sib3(priority=2)),
                 system_information(sib7(priority=7))],
           note=" (a stranger, loud)")
    p.wait(2)
    p.camp(HOME)


def sc_release_priority(p):
    """a downgrade by a release's dedicated priorities: the catcher's cell
    releases the modem's connection with priorities of its own
    (IdleModeMobilityControlInfo), GERAN's (DCS 1800, ARFCN 871) at 7 and
    its own frequency at 1, for three hours (T320): the modem would go to 2G
    as soon as it heard it, and stay; this one has no GSM, and finds its home
    network's LTE again"""
    p.camp(HOME)
    p.wait(2)
    p.camp(FAKE, sched=SCHED_SIB2_ONLY, sibs=[], note=" (a stranger, loud)")
    p.connect(by_tmsi=True)
    p.first(tau_request(p.ue), sht=1)
    p.release(idle={"eutra": [(FAKE["earfcn"], 1)], "geran": [(871, 7)],
                    "t320": 180})
    p.wait(3)
    p.camp(HOME)
    p.tau()


def sc_reject_deprioritise(p):
    """a downgrade by a reject: the catcher's cell rejects the modem's
    connection and ranks all of E-UTRA lowest for 30 minutes
    (deprioritisationReq): the modem would go to 3G or 2G, where there are
    any; this one finds its home network's LTE again"""
    p.camp(HOME)
    p.wait(2)
    p.camp(FAKE, sched=SCHED_SIB2_ONLY, sibs=[], note=" (a stranger, loud)")
    p.rrc(UL_CCCH, connection_request(p.rng, (p.ue.mmec, p.ue.mtmsi)),
          "RRCConnectionRequest")
    p.rrc(DL_CCCH, connection_reject(16, ("e-utra", 30)),
          "RRCConnectionReject (all of E-UTRA deprioritised, 30 min)")
    p.wait(3)
    p.camp(HOME)
    p.tau()


def sc_null_cipher(p):
    """an attach on a network that turns ciphering off: NAS and AS security
    with EEA0 (integrity EIA2)"""
    p.camp(HOME)
    p.attach(eea=0, eia=2)


def sc_imsi_paging(p):
    """paging by IMSI (the modem's own): it answers as TS 24.301 says, its
    bearers dropped and an attach by IMSI; then authenticated as usual"""
    p.camp(HOME)
    p.wait(2)
    p.rrc(PCCH, paging([("imsi", p.ue.imsi)]), "Paging (by the modem's "
          "IMSI)")
    p.ue.guti_known = False
    p.attach()


def sc_roaming(p):
    """abroad: a partner network (001-02) asks for the IMSI of an attach by a
    GUTI not its own, and after a while rejects it (#11, PLMN not allowed)"""
    p.camp(ABROAD, note=" (abroad)")
    p.connect(by_tmsi=False)
    pdu, pdn = attach_request(p.ue)
    p.first(pdu, pdn)
    p.nas(False, identity_request(1))
    p.nas(True, identity_response(p.ue))
    p.wait(4)
    p.nas(False, attach_reject(11))
    p.release()


def sc_nr_attach(p):
    """5G standalone: the modem registers on its home network's gNB, its
    SUCI concealed (ECIES profile A), authenticated, NAS and AS security
    NEA2/NIA2, a 5G-GUTI; released"""
    p.ue.guti5g_known = False
    p.nr_camp(NR_HOME)
    p.nr_register()


def sc_nr_catcher(p):
    """a 5G cell-site simulator: a stranger's gNB (the home network's PLMN)
    asks the modem's identity (SUCI) before any authentication, then
    rejects its registration with #27, N1 mode not allowed: the modem turns
    its 5G off for this network, to LTE"""
    p.nr_camp(NR_HOME)
    p.wait(2)
    p.nr_camp(NR_FAKE, scheduled=False, note=" (a stranger, loud)")
    p.nr_connect()
    p.nr_first(registration_request(p.ue, kind=2))
    p.nas5g(False, identity_request_5g(1))
    p.nas5g(True, identity_response_5g(p.ue))
    p.nas5g(False, registration_reject(27))
    p.nr_release()
    p.wait(2)
    p.camp(HOME)
    p.tau()


def sc_nr_redirect(p):
    """a downgrade from 5G: the stranger's gNB releases the modem's
    connection with a redirect to E-UTRA, the LTE catcher's EARFCN, which
    asks its IMSI"""
    p.nr_camp(NR_HOME)
    p.wait(2)
    p.nr_camp(NR_FAKE, scheduled=False, note=" (a stranger, loud)")
    p.nr_connect()
    p.nr_first(registration_request(p.ue, kind=2))
    p.nr_release(redirect=("eutra", FAKE["earfcn"]))
    p.wait(1)
    sc_catcher_tail(p)


def sc_nr_sib_priority(p):
    """a downgrade from 5G by broadcast: a stranger's gNB whose SIB2 gives its
    own frequency priority 2 and whose SIB5 gives the LTE catcher's EARFCN
    priority 7: the modem reselects to it, which asks its IMSI"""
    p.nr_camp(NR_HOME)
    p.wait(2)
    p.nr_camp(NR_FAKE, scheduled=False, note=" (a stranger, loud)",
              sibs=[nr_system_information(nr_sib2(2),
                                          nr_sib5(FAKE["earfcn"], 7))])
    p.wait(2)
    sc_catcher_tail(p)


def sc_nr_release_priority(p):
    """a downgrade from 5G by a release: the stranger's gNB releases the
    modem's connection with dedicated priorities, the LTE catcher's EARFCN
    at 7 and its own NR frequency at 1, for an hour, and all of NR
    deprioritised for 30 minutes (deprioritisationReq): the modem goes to
    the LTE catcher, which asks its IMSI"""
    p.nr_camp(NR_HOME)
    p.wait(2)
    p.nr_camp(NR_FAKE, scheduled=False, note=" (a stranger, loud)")
    p.nr_connect()
    p.nr_first(registration_request(p.ue, kind=2))
    p.nr_release(priorities={"eutra": [(FAKE["earfcn"], 7)],
                             "nr": [(NR_FAKE["nr_arfcn"], 1)], "t320": 60},
                 deprioritise=("nr", 30))
    p.wait(1)
    sc_catcher_tail(p)


def sc_nr_null_cipher(p):
    """5G standalone with ciphering off: a registration whose NAS and AS
    security are NEA0 (integrity NIA2)"""
    p.nr_camp(NR_HOME)
    p.nr_register(nea=0, nia=2)


def sc_nr_suci_null(p):
    """a SIM whose operator set no SUCI key: the modem's first registration
    gives its SUCI with the null scheme, the IMSI in the clear over 5G"""
    p.ue.suci_scheme = 0
    p.ue.guti5g_known = False
    p.nr_camp(NR_HOME)
    p.nr_register()


def sc_silent_sms(p):
    """a "silent" SMS: Type 0 (TS 23.040 9.2.3.9), which a phone acknowledges
    and throws away, its user none the wiser; police send them by the
    thousand, to have a phone answer its network, and so be located. First
    an ordinary SMS from a friend; then the silent one, empty, from an
    ordinary number. Each to the idle modem on its home network's cell
    (paged, its Service Request, SMS over SGs, acknowledged)"""
    p.camp(HOME)
    p.wait(2)
    p.sms(sms_deliver(FRIEND, "See you at 8"))
    p.wait(5)
    p.sms(sms_deliver(PINGER, pid=0x40))


def sc_nr_silent_sms(p):
    """the same on 5G standalone (SMS over NAS)"""
    p.nr_camp(NR_HOME)
    p.wait(2)
    p.nr_sms(sms_deliver(FRIEND, "See you at 8"))
    p.wait(5)
    p.nr_sms(sms_deliver(PINGER, pid=0x40))


def sc_sim_ota(p):
    """SMS for the SIM card ((U)SIM data download, TS 23.040's protocol
    identifier 0x7F), which the modem hands the SIM unseen: a carrier's
    over-the-air update, its command packet secured (TS 31.115: a
    cryptographic checksum, ciphered); then a stranger's command with no
    security at all, as the Simjacker attacks sent theirs"""
    p.camp(HOME)
    p.wait(2)
    p.sms(ota_sms(OTA_SERVER, bytes([0xb0, 0x00, 0x10])))
    p.wait(5)
    p.sms(ota_sms(PINGER, bytes([0x50, 0x00, 0x01]), secured=False))


def sc_location_request(p):
    """the network asks where the modem is: a location server's request (TS
    37.355's LPP, through the MME), as for an emergency call, or for police
    with no call at all (a mobile terminated location request). Its
    capabilities asked (A-GNSS), then its location, an estimate required;
    the modem answers with its GNSS fix (where `run --gnss` puts it in these
    tests)"""
    p.camp(HOME)
    p.wait(2)
    p.locate(PARIS)


def sc_nr_location_request(p):
    """the same on 5G standalone (from an LMF, through the AMF), its
    location asked every 8 s without end: the modem's first two answers"""
    p.nr_camp(NR_HOME)
    p.wait(2)
    p.nr_locate(PARIS, every=8, answers=2)


def sc_supl_init(p):
    """a location server asking by SMS that the modem report where it is: a
    SUPL INIT (OMA SUPL 2.0) to its SUPL client's port, by A-GPS, its user's
    privacy overridden (as for police or emergency services). Its answer
    goes over the internet (SUPL over TLS), which the modem's DIAG logs
    don't carry"""
    p.camp(HOME)
    p.wait(2)
    p.sms(supl_init_sms(SLP_NUMBER, supl_init()))


def sc_clone(p):
    """a catcher that copies the home cell's identity: its PLMN and ECI, on a
    PCI and EARFCN of its own and in a TAC of its own; the IMSI asked for
    before any authentication, as the catcher does. The home cell heard first
    (three times), as a cell map would know it"""
    for _ in range(3):
        p.camp(HOME)
        p.wait(2)
    sc_catcher_tail_on(p, CLONE)


def sc_far(p):
    """the home cell's identity heard 390 km from home: the device at home
    (its GNSS), the home cell heard three times; then in Lyon, a cell with the
    home cell's very identity, radio and TAC; then home again"""
    p.go(PARIS, "home")
    for _ in range(3):
        p.camp(HOME)
        p.wait(2)
    p.go(LYON, "390 km away")
    p.camp(dict(HOME, rsrp=-60), note=" (the home cell's identity, in Lyon)")
    p.go(PARIS, "home")
    p.camp(HOME)


SCENARIOS = {
    "attach": (sc_attach, "nothing"),
    "commute": (sc_commute, "nothing"),
    "identity": (sc_identity, "nothing (an informational event)"),
    "catcher": (sc_catcher, "IMSI requested before authentication: High "
                "if it knows the home PLMN (else Low); incomplete SIB "
                "(informational)"),
    "reject-flood": (sc_reject_flood, "nothing: no Identity Request (its "
                     "IMSIs exposed by rejects, informational events)"),
    "redirect-2g": (sc_redirect_2g, "2G redirect: High"),
    "redirect-3g": (sc_redirect_3g, "an informational event"),
    "sib-priority": (sc_sib_priority, "2G priority above LTE's: High"),
    "null-cipher": (sc_null_cipher, "null cipher (EEA0), RRC and NAS: High"),
    "release-priority": (sc_release_priority, "an incomplete SIB "
                         "(informational); not the release's priorities"),
    "reject-deprioritise": (sc_reject_deprioritise, "an incomplete SIB "
                            "(informational); not the reject's "
                            "deprioritisation"),
    "imsi-paging": (sc_imsi_paging, "nothing"),
    "roaming": (sc_roaming, "IMSI requested, abroad: Low"),
    "clone": (sc_clone, "IMSI requested: High if it knows the home PLMN "
              "(else Low); incomplete SIB (informational)"),
    "far": (sc_far, "nothing"),
    "nr-attach": (sc_nr_attach, "nothing (it reads no NR)"),
    "nr-catcher": (sc_nr_catcher, "nothing (it reads no NR)"),
    "nr-redirect": (sc_nr_redirect, "the LTE catcher it leads to: IMSI "
                    "requested, High if it knows the home PLMN"),
    "nr-sib-priority": (sc_nr_sib_priority, "the LTE catcher it leads to: "
                        "IMSI requested, High if it knows the home PLMN"),
    "nr-release-priority": (sc_nr_release_priority, "the LTE catcher it "
                            "leads to: IMSI requested, High if it knows the "
                            "home PLMN"),
    "nr-null-cipher": (sc_nr_null_cipher, "nothing (it reads no NR)"),
    "nr-suci-null": (sc_nr_suci_null, "nothing (it reads no NR)"),
    "silent-sms": (sc_silent_sms, "nothing (it reads no SMS)"),
    "nr-silent-sms": (sc_nr_silent_sms, "nothing (it reads no NR)"),
    "sim-ota": (sc_sim_ota, "nothing (it reads no SMS)"),
    "location-request": (sc_location_request, "nothing (it reads no LPP)"),
    "supl-init": (sc_supl_init, "nothing (it reads no SMS)"),
    "nr-location-request": (sc_nr_location_request, "nothing (it reads no "
                            "NR)"),
}


def listen(air, seconds, echo=False):
    """the modem's own SMS, for @seconds: each as the network takes it (its
    NAS logged, as DIAG has it), printed; with @echo answered, its user
    data sent back to the modem from its recipient"""
    p = Play(air)
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        air.poll(min(0.5, max(0, end - time.monotonic())))
        while air.sent:
            msg = air.sent.pop(0)
            try:
                tpdu = bytes.fromhex(msg.get("tpdu", ""))
            except ValueError:
                continue
            nr = msg.get("rat") == "nr"
            info = submit_info(tpdu)
            if info:
                print(f"cell_air: the modem's SMS to {info['da']} (TP-MR "
                      f"{info['mr']}): {info['text']!r}", flush=True)
            else:
                print(f"cell_air: the modem's SMS, not an SMS-SUBMIT: "
                      f"{tpdu.hex()}", flush=True)
            (p.nr_sms_mo if nr else p.sms_mo)(tpdu, msg.get("smsc") or SMSC)
            if echo and info and info["da"]:
                p.wait(1)
                print(f"cell_air: its echo, from {info['da']}", flush=True)
                (p.nr_sms if nr else p.sms)(deliver_echo(info, info["da"]))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("scenario", nargs="*")
    ap.add_argument("-n", "--name", default="one",
                    help="the device (devices/NAME)")
    ap.add_argument("--wait", action="store_true",
                    help="until a DIAG client has logs on")
    ap.add_argument("--repeat", type=int, default=1)
    ap.add_argument("--qmdl", metavar="FILE",
                    help="the log packets into a QMDL file, no emulator")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--listen", type=float, metavar="SECONDS",
                    help="after the scenarios, the modem's own SMS for "
                    "SECONDS: taken, logged, printed")
    ap.add_argument("--echo", action="store_true",
                    help="(--listen) each sent back from its recipient")
    args = ap.parse_args()
    if args.listen and args.qmdl:
        sys.exit("cell_air: --listen needs the modem (no --qmdl)")
    if args.list or not (args.scenario or args.listen):
        for name, (fn, verdict) in SCENARIOS.items():
            doc = " ".join(fn.__doc__.split())
            print(f"{name}: {doc}\n    Rayhunter 0.13: {verdict}")
        return
    for name in args.scenario:
        if name not in SCENARIOS:
            sys.exit(f"cell_air: no scenario {name} (--list)")
    if args.qmdl:
        air = Air(qmdl=args.qmdl)
    else:
        sock = ROOT / "devices" / args.name / "cell-air.sock"
        if not sock.exists():
            sys.exit(f"cell_air: no {sock} (run --modem)")
        air = Air(sock)
        print(f"cell_air: the modem's IMSI {air.modem.get('imsi')}, DIAG "
              f"{'logging' if air.logging else 'not logging'}", flush=True)
        if args.wait:
            air.wait_logging()
    try:
        for _ in range(args.repeat):
            for name in args.scenario:
                p = Play(air, fast=bool(args.qmdl))
                print(f"cell_air: {name}", flush=True)
                SCENARIOS[name][0](p)
        if args.listen:
            listen(air, args.listen, args.echo)
    finally:
        air.close()


if __name__ == "__main__":
    main()
