#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The shared Wi-Fi air around emulated Flipper Ones' MT7921 radios: what
each puts on a channel, the others on it hear.

    scripts/wifi_air.py [-n NAME]... [--beacon-channel CH] [--beacon-ssid S]
                        [--beacon-security open|wpa2|wpa2-eap|wpa3|
                                           wpa3-transition] [--beacon-psk P]
                        [--beacon-td] [--beacon-ip internet|portal|none]
                        [--clients N] [--client-psk SSID=PASS]...
                        [--client-wpa3 SSID=PASS]...
                        [--client-eap SSID=METHOD:IDENTITY:PASSWORD]...
                        [--no-clients] [--no-beacon] [--quiet]
    scripts/wifi_air.py --selftest      its handshakes and IP, no device

Connects to each device's Wi-Fi air (devices/NAME/wifi-air.sock, from
`run --wifi-air`; "one" unless told) and is the medium between them: a frame
one device transmits on a channel (its {"tx": ...} line) is relayed to every
other device as a frame heard on that channel (an {"rx": ...} line), which a
chip sniffing the channel hears. With two or more devices this is how one
Flipper's radio hears another's.

So that a single device has an air to hear, the medium also hosts simulated
participants of its own on the test channel (--beacon-channel, 6 by default):

  - a test access point (--beacon-ssid, POMEGRANATE-TEST) that beacons,
    answers probes, and takes clients through open-system authentication and
    association. It is open by default; --beacon-security wpa2 makes it
    WPA2-Personal (--beacon-psk, pomegranate-test by default): WPA2 in its
    beacon (the privacy bit and an RSN element), the 4-way handshake after an
    association (EAPOL-Key, its GTK wrapped in message 3), then its data
    protected (CCMP) — a handshake a monitor can capture and, knowing the
    passphrase, check; wpa2-eap makes it WPA2-Enterprise (802.1X: PEAP and
    EAP-TTLS, scripts/air_eap.py); wpa3 WPA3-Personal (SAE, then AKM 8's
    4-way handshake, management frames protected: scripts/air_sae.py), and
    wpa3-transition both WPA2 and WPA3 (--beacon-td telling its SAE clients
    Transition Disable). Behind it a network (--beacon-ip,
    scripts/air_ip.py): its clients' DHCP server, DNS server and web, with
    the internet behind it (each OS's captive-portal check answered as the
    real one answers it), or a captive portal in front of it (portal: DNS
    answering itself, the web redirected to a sign-in page until a client
    signs in; portal-api also names its API in DHCP, RFC 8910), or none;
  - a few reactive client devices (--clients, 3 by default) that probe with
    randomised MACs and no network name (as phones and laptops do now), join
    the test network (or a device's own AP: an open one, or a WPA2 one named
    with --client-psk SSID=PASS), carry a little traffic, and — when a
    deauthentication is put on the air at them — drop and handshake back in
    (on WPA3, PMF: an unprotected one they ignore). A network offering WPA3
    they join with SAE; one offering WPA2 only, with the same name, they join
    with WPA2 (a downgrade) unless they know it as WPA3 (--client-wpa3; the
    medium's own transition network's third client of each three; or told
    Transition Disable). On a network they speak IP as their OS does (Android, Windows, Apple
    in turn): DHCP, ARP, DNS, TCP and HTTP; its captive-portal check, and
    behind a portal its sign-in form filled in (user<i>@air.test,
    user<i>-wifi) and submitted, then the check again — a device's own
    portal (scripts/wifi_portal.py, or POMEGRANATE's) gets real clients.
    They are the shared-air equivalent of the in-C air (mt7921.c's
    air_stas[]): a monitor on the channel hears a populated network, not a
    lone beacon.

--no-clients drops the simulated clients; --no-beacon drops the medium's own
test network (any clients then join a device's own AP instead, e.g. a Flipper
running one). Both together is the bare relay, for two real devices that only
want to hear each other.

Each frame is logged by its source and what it is (a beacon, a probe, an
authentication, data), with its SSID where it has one. --quiet logs nothing.

This is scaffolding for POMEGRANATE (github.com/KaraZajac/POMEGRANATE): a
real shared air for the emulator to build the platform against. Standard
library only.
"""
import argparse
import hmac
import json
import os
import pathlib
import random
import selectors
import socket
import struct
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import air_crypto as ac                 # noqa: E402
import air_eap as ae                    # noqa: E402
import air_ip as ai                     # noqa: E402
import air_sae as sae                   # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent

BROADCAST = b"\xff\xff\xff\xff\xff\xff"
TEST_BSSID = b"\x02\x00\x00\x50\x4f\x4d"        # locally administered, "POM"
# supported rates, as a beacon/probe/association carries them
RATES = bytes([1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x18, 0x30, 0x48])
# a WPA2-PSK RSN element body (version 1; CCMP group and pairwise ciphers; the
# PSK AKM; no RSN capabilities) — the same element the MT7921 model's WPA2 AP
# emits, so a monitor classifies a secured beacon as WPA2
RSN_WPA2 = bytes([1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4,
                  1, 0, 0, 0x0f, 0xac, 2, 0, 0])
RSN_IE = bytes([48, len(RSN_WPA2)]) + RSN_WPA2
# ... and WPA2-Enterprise's: its AKM 802.1X (1)
RSN_EAP = RSN_WPA2[:-3] + bytes([1, 0, 0])
RSN_IE_EAP = bytes([48, len(RSN_EAP)]) + RSN_EAP
# ... WPA3-Personal's: SAE's AKM (8), its management frames protected and
# that required (MFPR, MFPC); and transition mode's, PSK's and SAE's AKMs,
# management frame protection offered (MFPC)
RSN_SAE = RSN_WPA2[:12] + bytes([1, 0, 0, 0x0f, 0xac, 8, 0xc0, 0])
RSN_IE_SAE = bytes([48, len(RSN_SAE)]) + RSN_SAE
RSN_TRANS = RSN_WPA2[:12] + bytes([2, 0, 0, 0x0f, 0xac, 2, 0, 0x0f, 0xac, 8,
                                   0x80, 0])
RSN_IE_TRANS = bytes([48, len(RSN_TRANS)]) + RSN_TRANS
RSN_IES = {"wpa2": RSN_IE, "wpa2-eap": RSN_IE_EAP, "wpa3": RSN_IE_SAE,
           "wpa3-transition": RSN_IE_TRANS}
MFPR, MFPC = 0x40, 0x80                 # RSN capabilities: MFP required, able
LLC_EAPOL = b"\xaa\xaa\x03\x00\x00\x00\x88\x8e"   # 802.1X over LLC/SNAP
# WMM's information element (QoS), which a client's association carries, as
# a phone's or laptop's does: an AP then sends it QoS data
WMM_IE = bytes([221, 7, 0, 0x50, 0xf2, 2, 0, 1, 0])


def data_hdr(f):
    """a data frame's header length: 26 with QoS, 24 without"""
    return 26 if f[0] & 0x80 else 24
# what a client carries: an LLC/SNAP frame of the local experimental
# ethertype (IEEE 802's 0x88b5), "wifi_air" and its name, which an AP's
# host receives as such (once decrypted, on a secured network)
LLC_LOCAL = b"\xaa\xaa\x03\x00\x00\x00\x88\xb5"
SNAP = LLC_LOCAL[:6]                    # LLC/SNAP's header: an ethertype next


def payload(name):
    """a client's uplink payload: 64 bytes"""
    b = LLC_LOCAL + b"wifi_air " + name.encode()
    return b + bytes(64 - len(b))

# an EAPOL-Key frame's Key Information bits (IEEE 802.11 12.7.2)
KI_V2 = 2                               # HMAC-SHA1 MIC, AES key wrap
KI_PAIRWISE, KI_INSTALL, KI_ACK = 1 << 3, 1 << 6, 1 << 7
KI_MIC, KI_SECURE, KI_ENC = 1 << 8, 1 << 9, 1 << 12
MIC_AT = 81                             # its MIC, in the EAPOL frame


def eapol_key(info, replay, nonce, data=b"", key_len=16):
    """an EAPOL-Key frame (version 2, the RSN descriptor), its MIC zero"""
    body = (bytes([2]) + struct.pack(">HHQ", info, key_len, replay) + nonce +
            bytes(16 + 8 + 8 + 16) + struct.pack(">H", len(data)) + data)
    return bytes([2, 3]) + struct.pack(">H", len(body)) + body


def eapol_key_fields(e):
    """an EAPOL-Key frame's info, replay counter, nonce and key data; None
    for anything else"""
    if len(e) < 99 or e[1] != 3 or e[4] != 2:
        return None
    info, _, replay = struct.unpack_from(">HHQ", e, 5)
    n = struct.unpack_from(">H", e, 97)[0]
    return {"info": info, "replay": replay, "nonce": e[17:49],
            "data": e[99:99 + n]}


def _mic(kck, e, akm):
    """an EAPOL-Key frame's MIC: AKM 8's (SAE) AES-CMAC, else HMAC-SHA1"""
    return (sae.eapol_mic(kck, e) if akm == 8 else ac.eapol_mic(kck, e))[:16]


def mic_set(kck, e, akm=2):
    """@e with its MIC, under @kck"""
    return e[:MIC_AT] + _mic(kck, e, akm) + e[MIC_AT + 16:]


def mic_good(kck, e, akm=2):
    zero = e[:MIC_AT] + bytes(16) + e[MIC_AT + 16:]
    return hmac.compare_digest(_mic(kck, zero, akm), e[MIC_AT:MIC_AT + 16])


def ki_ver(akm):
    """the Key Information's descriptor version: AKM 8's 0 (AKM-defined),
    else 2 (HMAC-SHA1, AES key wrap)"""
    return 0 if akm == 8 else KI_V2


def pair_keys(pmk, aa, spa, anonce, snonce, akm=2):
    """the PTK (KCK, KEK, TK): AKM 8's by KDF-SHA256, else by the PRF"""
    return (sae.ptk if akm == 8 else ac.ptk)(pmk, aa, spa, anonce, snonce)


def which_message(info):
    """which of the 4-way handshake's messages an EAPOL-Key frame is"""
    if info & KI_ACK:
        return 3 if info & KI_MIC else 1
    return 4 if info & KI_SECURE else 2


def ccmp(tk, frame, pn, encrypt=True, keyid=0):
    """a data frame (three addresses, QoS or not) protected with CCMP under
    @tk (its key ID @keyid: a group key's 1 or 2) at packet number @pn, or
    (encrypt=False) a protected one opened: the frame in the clear, or None
    if its MIC fails (IEEE 802.11 12.5.3)"""
    data = (frame[0] >> 2) & 3 == 2         # (a management frame's: PMF's)
    hdr_len = data_hdr(frame) if data else 24
    fc0, fc1 = frame[0], frame[1]
    if encrypt:
        pn_b = pn.to_bytes(6, "big")
        head = bytes([fc0, fc1 | 0x40]) + frame[2:hdr_len]
        body = frame[hdr_len:]
        ccmp_hdr = bytes([pn_b[5], pn_b[4], 0, 0x20 | keyid << 6, pn_b[3],
                          pn_b[2], pn_b[1], pn_b[0]])
    else:
        head, ccmp_hdr = frame[:hdr_len], frame[hdr_len:hdr_len + 8]
        body = frame[hdr_len + 8:]
        pn_b = bytes([ccmp_hdr[7], ccmp_hdr[6], ccmp_hdr[5], ccmp_hdr[4],
                      ccmp_hdr[1], ccmp_hdr[0]])
    tid = head[24] & 0x0f if hdr_len == 26 else 0
    aad = (bytes([fc0 & 0x8f if data else fc0, (fc1 & 0x47) | 0x40]) +
           head[4:22] + bytes([head[22] & 0x0f, 0]) +
           (bytes([tid, 0]) if hdr_len == 26 else b""))
    # (the nonce's flags: the priority, or for a management frame its
    # Management bit)
    nonce = bytes([tid if data else 0x10]) + head[10:16] + pn_b
    out = ac.ccm(tk, nonce, aad, body, encrypt)
    if out is None:
        return None
    if encrypt:
        return head + ccmp_hdr + out
    return bytes([head[0], head[1] & ~0x40 & 0xff]) + head[2:] + out


def kdes(kd):
    """message 3's key data's KDEs (00-0f-ac's): their data type -> data
    (1 the GTK, 9 the IGTK, 0x20 Transition Disable)"""
    out, i = {}, 0
    while i + 2 <= len(kd):
        t, ln = kd[i], kd[i + 1]
        if t == 0xdd and ln >= 4 and kd[i + 2:i + 5] == b"\x00\x0f\xac":
            out[kd[i + 5]] = bytes(kd[i + 6:i + 2 + ln])
        i += 2 + ln
    return out


def gtk_of(kd):
    """message 3's key data's GTK KDE: (the GTK, its key ID), or (None, 0)"""
    g = kdes(kd).get(1)
    return (g[2:], g[0] & 3) if g and len(g) >= 18 else (None, 0)


def rsn_caps(ies):
    """an element list's RSN element's capabilities (MFPR, MFPC), 0 without"""
    i = 0
    while i + 2 <= len(ies):
        eid, ln = ies[i], ies[i + 1]
        if eid == 48 and ln >= 8:
            b = ies[i + 2:i + 2 + ln]
            at = 8 + 4 * struct.unpack_from("<H", b, 6)[0]
            if at + 2 > len(b):
                return 0
            at += 2 + 4 * struct.unpack_from("<H", b, at)[0]
            return struct.unpack_from("<H", b, at)[0] if at + 2 <= len(b) \
                else 0
        i += 2 + ln
    return 0


def rsn_akms(ies):
    """the AKM suites of an element list's RSN element (their last bytes:
    2 PSK, 8 SAE, 1 802.1X), or None without one"""
    i = 0
    while i + 2 <= len(ies):
        eid, ln = ies[i], ies[i + 1]
        if eid == 48 and ln >= 8:
            b = ies[i + 2:i + 2 + ln]
            n = struct.unpack_from("<H", b, 6)[0]           # pairwise count
            at = 8 + 4 * n
            if at + 2 > len(b):
                return set()
            m = struct.unpack_from("<H", b, at)[0]
            return {b[at + 2 + 4 * k + 3] for k in range(m)
                    if at + 2 + 4 * k + 4 <= len(b)}
        i += 2 + ln
    return None


# ------------------------------------------------------------ 802.11 frames
def hdr(fc, a1, a2, a3, seq):
    """an 802.11 header: frame control, no duration, three addresses, @seq"""
    return (struct.pack("<HH", fc, 0) + a1 + a2 + a3 +
            struct.pack("<H", (seq & 0xfff) << 4))


def _net_body(ssid, channel, security="open"):
    """the fixed body and elements a beacon and a probe response share: an ESS
    @ssid on @channel, open or (security="wpa2") advertising WPA2 — the privacy
    bit set in the capability field and an RSN element appended"""
    ssid_b = ssid.encode()[:32] if isinstance(ssid, str) else ssid[:32]
    secured = security not in (None, "open")
    body = struct.pack("<Q", int(time.time() * 1_000_000))  # timestamp
    body += struct.pack("<H", 100)              # beacon interval (TU)
    body += struct.pack("<H", 0x0011 if secured else 0x0001)  # cap: ESS(+Privacy)
    body += bytes([0, len(ssid_b)]) + ssid_b    # SSID element
    body += RATES
    body += bytes([3, 1, channel])              # DS parameter set
    if secured:                                 # RSN element: its kind's
        body += RSN_IES.get(security, RSN_IE)
    return body


def beacon(bssid, ssid, channel, seq, security="open"):
    """an 802.11 beacon frame: @ssid on @channel, open or WPA2 (security=)"""
    return (hdr(0x0080, BROADCAST, bssid, bssid, seq) +
            _net_body(ssid, channel, security))


def probe_resp(bssid, dst, ssid, channel, seq, security="open"):
    """a probe response to @dst: @ssid on @channel, open or WPA2 (security=)"""
    return (hdr(0x0050, dst, bssid, bssid, seq) +
            _net_body(ssid, channel, security))


def probe_req(sta, seq, channel, ssid=b"", wps=b""):
    """a probe request from @sta: for @ssid, or (empty) any network"""
    return (hdr(0x0040, BROADCAST, sta, BROADCAST, seq) +
            bytes([0, len(ssid)]) + ssid + RATES + bytes([3, 1, channel]) +
            wps)


def auth(dst, src, bssid, seq, authseq, status=0):
    """an open-system authentication frame (algorithm 0)"""
    return hdr(0x00b0, dst, src, bssid, seq) + struct.pack("<HHH", 0,
                                                           authseq, status)


def auth_sae(dst, src, bssid, seq, aseq, status=0, body=b""):
    """an SAE authentication frame (algorithm 3): a commit (@aseq 1) or a
    confirm (2), its @body air_sae's"""
    return hdr(0x00b0, dst, src, bssid, seq) + \
        struct.pack("<HHH", sae.SAE_ALG, aseq, status) + body


def assoc_req(bssid, sta, ssid, seq, wps=b"", rsn=b""):
    """@sta's association request to @bssid for @ssid (its RSN element
    @rsn for a secured network)"""
    ssid_b = ssid.encode()[:32] if isinstance(ssid, str) else ssid[:32]
    body = struct.pack("<HH", 0x0011 if rsn else 0x0001, 10)  # cap, listen
    body += bytes([0, len(ssid_b)]) + ssid_b + RATES + rsn + WMM_IE + wps
    return hdr(0x0000, bssid, sta, bssid, seq) + body


def assoc_resp(sta, bssid, aid, seq, status=0):
    """@bssid's association response to @sta: @status, the client's @aid"""
    body = struct.pack("<HHH", 0x0001, status, 0xc000 | aid) + RATES
    return hdr(0x0010, sta, bssid, bssid, seq) + body


def deauth(dst, src, bssid, seq, reason=7):
    """a deauthentication of @dst (its @reason)"""
    return hdr(0x00c0, dst, src, bssid, seq) + struct.pack("<H", reason)


def data_up(bssid, sta, seq, payload, tid=0, da=None):
    """QoS data from client @sta to its AP (to the distribution system; its
    destination @da, the AP's own host unless told)"""
    return hdr(0x0188, bssid, sta, da or bssid, seq) + \
        struct.pack("<H", tid) + payload


def data_down(sta, bssid, seq, payload, tid=0):
    """QoS data from the AP to client @sta, or to all (from the distribution
    system: from the AP's own host)"""
    return hdr(0x0288, sta, bssid, bssid, seq) + struct.pack("<H", tid) + \
        payload


def wps_str(kind, s):
    """a WPS attribute holding a string"""
    b = s.encode()
    return struct.pack(">HH", kind, len(b)) + b


def wps_elem(name, cat, sub):
    """a WPS element, as a client's probe/association carries it: its name
    (0x1011) and primary device type (0x1054, a category and subcategory) —
    what a monitor reads to say a phone from a laptop"""
    attrs = (struct.pack(">HH", 0x1054, 8) + struct.pack(">H", cat) +
             b"\x00\x50\xf2\x04" + struct.pack(">H", sub))
    attrs += wps_str(0x1011, name)
    body = b"\x00\x50\xf2\x04" + attrs
    return bytes([221, len(body)]) + body


def type_sub(f):
    """a frame's type (0 mgmt, 1 control, 2 data) and subtype"""
    return (f[0] >> 2) & 3, (f[0] >> 4) & 0xf


def addrs(f):
    """its first three addresses"""
    return f[4:10], f[10:16], f[16:22]


def net_open(f):
    """a beacon/probe-response's network is open (its privacy bit clear)"""
    return len(f) >= 36 and not (struct.unpack_from("<H", f, 34)[0] & 0x10)


def net_psk(f):
    """a beacon/probe-response's network is WPA2-Personal (an RSN element
    with the PSK AKM)"""
    akms = rsn_akms(f[36:]) if len(f) >= 36 else None
    return bool(akms) and 2 in akms


def net_eap(f):
    """... or WPA2-Enterprise (its AKM 802.1X)"""
    akms = rsn_akms(f[36:]) if len(f) >= 36 else None
    return bool(akms) and 1 in akms


def net_sae(f):
    """... or WPA3-Personal, or offering it (its AKM SAE)"""
    akms = rsn_akms(f[36:]) if len(f) >= 36 else None
    return bool(akms) and 8 in akms


def ie_ssid(ies):
    """the SSID element's value (bytes) from an element list, or None"""
    i = 0
    while i + 2 <= len(ies):
        eid, ln = ies[i], ies[i + 1]
        if eid == 0:
            return ies[i + 2:i + 2 + ln]
        i += 2 + ln
    return None


def rand_mac():
    """a random MAC a device probes under: locally administered, unicast"""
    b = bytearray(random.randbytes(6))
    b[0] = (b[0] | 0x02) & 0xfe
    return bytes(b)


# --------------------------------------------------------- the test network
class AP:
    """the medium's own access point: beacons, answers probes, and runs
    open-system authentication and association for the clients. Open by
    default; security="wpa2" makes it WPA2-Personal with the passphrase
    @psk: WPA2 in its beacon and probe response, the 4-way handshake after
    an association (its GTK in message 3), then its data protected (CCMP)"""
    name = "AP"

    def __init__(self, bssid, ssid, channel, dbm=-48, security="open",
                 psk=None, users=None, offer="peap", cert=None, ip=None,
                 td=False):
        self.bssid, self.ssid, self.channel = bssid, ssid, channel
        self.security = security
        self.band = 2 if channel > 14 else 1
        self.dbm, self.seq = dbm, 0
        self.clients = {}                       # MAC -> AID
        self.ups = {}                           # MAC -> uplink frames seen
        self.next_aid = 2
        self.next_beacon = 0.0
        self.tx = []
        self.pmk = (ac.psk_pmk(psk, ssid.encode())
                    if security in ("wpa2", "wpa3-transition") else None)
        # WPA3: SAE with each client (its password @psk), the IGTK its
        # management frames are protected under, and Transition Disable
        # (@td) told to its SAE clients in message 3
        self.psk, self.saes, self.td = psk, {}, td
        self.igtk = os.urandom(16)
        self.gtk = os.urandom(16)
        self.sa = {}                            # MAC -> its handshake, keys
        # WPA2-Enterprise: its EAP server's users (identity -> password), the
        # method it offers first, its certificate (another's: a twin's), and
        # each MS-CHAPv2 response or password its server was given
        self.users, self.offer, self.cert = users or {}, offer, cert
        self.captured = []
        # the network behind it (air_ip.Net: DHCP, DNS, the web), with the
        # internet behind it (ip="internet") or a captive portal in front
        # ("portal"; "portal-api" naming its API in DHCP), or none
        self.net = (ai.Net(bssid, portal=ip.startswith("portal"),
                           api=ip == "portal-api")
                    if ip in ("internet", "portal", "portal-api") else None)
        self.gpn = 0                            # the GTK's packet number
        self.notes = []

    def _seq(self):
        self.seq = (self.seq + 1) & 0xfff
        return self.seq

    def _emit(self, frame):
        self.tx.append((self.channel, self.band, self.dbm, frame))

    def next_due(self, now):
        due = [self.next_beacon] + [sa["due"] for sa in self.sa.values()
                                    if sa["due"]]
        if self.net:
            due.append(self.net.next_due())
        return max(0.0, min(due) - now)

    def tick(self, now):
        if now >= self.next_beacon:
            self._emit(beacon(self.bssid, self.ssid, self.channel,
                              self._seq(), self.security))
            self.next_beacon = now + 0.1
        for mac, sa in list(self.sa.items()):   # a message unanswered: again
            if sa["due"] and now >= sa["due"]:
                if sa["tries"] >= 4 or sa["m"] == "failed":   # (let go)
                    self.sa.pop(mac)
                    self.clients.pop(mac, None)
                    self._emit(deauth(mac, self.bssid, self.bssid,
                                      self._seq(), 23 if sa["m"] == "eap"
                                      or sa["m"] == "failed" else 15))
                    continue
                if sa["m"] == "eap":
                    self._emit(data_down(mac, self.bssid, self._seq(),
                                         LLC_EAPOL + ae.eapol(0, sa["last"]),
                                         7))
                    sa["tries"] += 1
                    sa["due"] = now + 1.0
                    continue
                self._send_key(mac, sa, now, again=True)
        if self.net:                            # (its TCP's retries)
            self.net.tick(now)
            self._net_out()

    def _net_out(self):
        """its network's frames onto the air: to a client (under its PTK on
        a secured network), or to all (under the GTK, key ID 1)"""
        for dst, etype, p in self.net.out():
            body = SNAP + struct.pack("!H", etype) + p
            if dst[0] & 1:
                f = data_down(dst, self.bssid, self._seq(), body)
                if self.security != "open":
                    self.gpn += 1
                    f = ccmp(self.gtk, f, self.gpn, keyid=1)
                self._emit(f)
            elif dst in self.clients:
                self._emit(self._data(dst, body))
        self.notes += self.net.notes
        self.net.notes.clear()

    def _send_key(self, mac, sa, now, again=False):
        """message 1, or 3 once the client's message 2 came, of the 4-way
        handshake to @mac, each with a new replay counter"""
        sa["replay"] += 1
        akm = sa.get("akm", 2)
        if sa["m"] == 1:
            e = eapol_key(ki_ver(akm) | KI_PAIRWISE | KI_ACK, sa["replay"],
                          sa["anonce"])
        else:
            # its RSN element (the beacon's), the GTK; with PMF the IGTK
            # (key ID 4, its packet number 0); Transition Disable if told
            plain = (RSN_IES.get(self.security, RSN_IE) +
                     bytes([0xdd, 22, 0, 0x0f, 0xac, 1, 1, 0]) + self.gtk)
            if sa.get("pmf"):
                plain += (bytes([0xdd, 28, 0, 0x0f, 0xac, 9, 4, 0]) +
                          bytes(6) + self.igtk)
            if self.td and akm == 8:
                plain += bytes([0xdd, 5, 0, 0x0f, 0xac, 0x20, 1])
            if len(plain) % 8 or len(plain) < 16:   # (padded: 0xdd, 0s)
                plain += b"\xdd" + bytes(-(len(plain) + 1) % 8)
            e = mic_set(sa["kck"], eapol_key(
                ki_ver(akm) | KI_PAIRWISE | KI_INSTALL | KI_ACK | KI_MIC |
                KI_SECURE | KI_ENC, sa["replay"], sa["anonce"],
                ac.aes_wrap(sa["kek"], plain)), akm)
        self._emit(data_down(mac, self.bssid, self._seq(), LLC_EAPOL + e, 7))
        sa["tries"] = sa["tries"] + 1 if again else 1
        sa["due"] = now + 1.0

    def hear(self, f, ch, dbm, now):
        if ch != self.channel or len(f) < 24:
            return
        t, sub = type_sub(f)
        a1, a2, _ = addrs(f)
        if t == 0 and sub == 4:                 # probe request
            ssid = ie_ssid(f[24:])
            if ssid in (b"", None, self.ssid.encode()):
                self._emit(probe_resp(self.bssid, a2, self.ssid,
                                      self.channel, self._seq(),
                                      self.security))
        elif t == 0 and sub == 11 and a1 == self.bssid and len(f) >= 30:
            alg, aseq, status = struct.unpack_from("<HHH", f, 24)
            if alg == 0 and aseq == 1 and self.security != "wpa3":
                self._emit(auth(a2, self.bssid, self.bssid, self._seq(), 2, 0))
            elif alg == sae.SAE_ALG and self.security.startswith("wpa3"):
                self._sae(bytes(a2), aseq, status, f[30:])
        elif t == 0 and sub == 0 and a1 == self.bssid:      # assoc request
            mac, ies = bytes(a2), f[28:]
            akm = 8 if 8 in (rsn_akms(ies) or ()) else 2
            if self.security.startswith("wpa3") and (
                    akm == 8 and not getattr(self.saes.get(mac), "accepted",
                                             False) or
                    akm != 8 and self.security == "wpa3"):
                self._emit(assoc_resp(mac, self.bssid, 0, self._seq(), 43))
                return                          # (no SAE first: refused)
            aid = self.clients.get(a2)
            if aid is None:
                aid, self.next_aid = self.next_aid, self.next_aid + 1
            self.clients[a2] = aid
            self._emit(assoc_resp(a2, self.bssid, aid, self._seq(), 0))
            if self.security in ("wpa2", "wpa3", "wpa3-transition"):
                sa = {"m": 1, "replay": 0, "anonce": os.urandom(32),
                      "tk": None, "pn": 0, "tries": 0, "due": 0.0,
                      "akm": akm, "pmk": self.saes[mac].pmk if akm == 8
                      else self.pmk,
                      "pmf": self.security.startswith("wpa3") and
                      bool(rsn_caps(ies) & MFPC)}
                self.sa[mac] = sa               # the 4-way handshake
                self._send_key(mac, sa, now)
            elif self.security == "wpa2-eap":   # 802.1X first: EAP
                srv = ae.Server(self.users, self.offer, self.cert)
                sa = {"m": "eap", "replay": 0, "anonce": os.urandom(32),
                      "tk": None, "pn": 0, "tries": 1, "due": now + 1.0,
                      "srv": srv, "last": srv.start()}
                self.sa[bytes(a2)] = sa
                self._emit(data_down(bytes(a2), self.bssid, self._seq(),
                                     LLC_EAPOL + ae.eapol(0, sa["last"]), 7))
        elif t == 0 and sub in (10, 12):        # disassoc / deauth
            if a1 == BROADCAST and a2 == self.bssid:
                self.clients.clear()            # all our clients off
                self.sa.clear()
            gone = bytes(a2 if a1 == self.bssid else a1)
            self.clients.pop(gone, None)
            self.sa.pop(gone, None)
        elif t == 2 and a1 == self.bssid and a2 in self.clients:  # uplink
            mac, sa, hl = bytes(a2), self.sa.get(bytes(a2)), data_hdr(f)
            if f[1] & 0x40:                     # protected: its keys's
                f = ccmp(sa["tk"], f, 0, False) if sa and sa["tk"] else None
                if not f:
                    return
            elif f[hl:hl + 8] == LLC_EAPOL:     # EAP, the 4-way handshake
                if sa and sa["m"] == "eap":
                    self._eap(mac, sa, f[hl + 8:], now)
                else:
                    self._eapol(mac, sa, f[hl + 8:], now)
                return
            elif self.security != "open":       # (nothing else unprotected)
                return
            self.ups[mac] = self.ups.get(mac, 0) + 1
            if f[hl:hl + 6] == SNAP and f[hl:hl + 8] != LLC_LOCAL:
                if self.net:                    # IP, ARP: its network's
                    self.net.receive(bytes(f[16:22]), mac, int.from_bytes(
                        f[hl + 6:hl + 8], "big"), f[hl + 8:])
                    self._net_out()
            elif self.ups[mac] % 3 == 0:        # answer now and then
                self._emit(self._data(mac, bytes(64)))

    def _sae(self, mac, aseq, status, body):
        """SAE with a client, as Linux's AP has it: its commit answered with
        ours, its confirm checked and answered with ours; a bad one
        refused"""
        if aseq == 1 and status == 0:
            s = sae.Sae(self.psk, self.bssid, mac)
            if not s.take_commit(body):
                self._emit(auth_sae(mac, self.bssid, self.bssid, self._seq(),
                                    1, 1))
                return
            self.saes[mac] = s
            self._emit(auth_sae(mac, self.bssid, self.bssid, self._seq(), 1,
                                0, s.commit()))
        elif aseq == 2 and status == 0 and mac in self.saes:
            s = self.saes[mac]
            if not s.take_confirm(body):        # (another password)
                self.saes.pop(mac)
                self._emit(auth_sae(mac, self.bssid, self.bssid, self._seq(),
                                    2, 15))
                return
            s.accepted = True
            self._emit(auth_sae(mac, self.bssid, self.bssid, self._seq(), 2,
                                0, s.confirm()))

    def _eap(self, mac, sa, e, now):
        """802.1X: the client's EAPOL-Start (the request again) or its EAP
        response, answered by its server; on its success the 4-way
        handshake, its PMK the MSK's first 32 bytes; on a failure, let go"""
        if len(e) >= 2 and e[1] == 1:           # EAPOL-Start
            out = sa["last"]
        elif len(e) >= 8 and e[1] == 0:
            out = sa["srv"].answer(e[4:4 + int.from_bytes(e[2:4], "big")])
            if out is None:
                return
        else:
            return
        sa["last"], sa["tries"], sa["due"] = out, 1, now + 1.0
        self._emit(data_down(mac, self.bssid, self._seq(),
                             LLC_EAPOL + ae.eapol(0, out), 7))
        got = sa["srv"].captured                # (as each comes: a client
        self.captured += got[sa.get("ncap", 0):]    # may leave mid-way)
        sa["ncap"] = len(got)
        code = out[0]
        if code == ae.SUCCESS:
            sa.update(m=1, pmk=sa["srv"].msk[:32], tries=0)
            self._send_key(mac, sa, now)
        elif code == ae.FAILURE:
            sa.update(m="failed", due=now + 0.2)

    def _eapol(self, mac, sa, e, now):
        """a client's message 2 or 4"""
        k = eapol_key_fields(e)
        if not sa or not k or k["replay"] != sa["replay"]:
            return
        m = which_message(k["info"])
        akm = sa.get("akm", 2)
        if m == 2 and sa["m"] == 1:
            ptk = pair_keys(sa.get("pmk") or self.pmk, self.bssid, mac,
                            sa["anonce"], k["nonce"], akm)
            if not mic_good(ptk[:16], e, akm):
                return                          # (a wrong passphrase)
            sa.update(m=3, kck=ptk[:16], kek=ptk[16:32], ptk=ptk)
            self._send_key(mac, sa, now)
        elif m == 4 and sa["m"] == 3 and mic_good(sa["kck"], e, akm):
            sa.update(m=0, tk=sa["ptk"][32:48], due=0.0)

    def _data(self, mac, payload):
        """data down to @mac: protected once its keys are in"""
        f = data_down(mac, self.bssid, self._seq(), payload)
        sa = self.sa.get(mac)
        if sa and sa["tk"]:
            sa["pn"] += 1
            f = ccmp(sa["tk"], f, sa["pn"])
        return f

    def drain(self):
        tx, self.tx = self.tx, []
        return tx


# ----------------------------------------------------------- client devices
SCAN, AUTHING, ASSOCING, KEYING, UP, EAPING = range(6)

# the kinds of client, each its WPS primary device type (category,
# subcategory, as the in-C air uses), signal, and how often it has traffic
KINDS = [
    {"model": "Phone",  "cat": 10, "sub": 5, "dbm": -55, "every": 1.5,
     "os": "android"},
    {"model": "Laptop", "cat": 1,  "sub": 5, "dbm": -63, "every": 2.5,
     "os": "windows"},
    {"model": "Tablet", "cat": 1,  "sub": 9, "dbm": -58, "every": 2.0,
     "os": "apple"},
]


class Client:
    """a reactive station: probes (randomised MAC, no network name), joins an
    open network it hears, or a WPA2-Personal one it has the passphrase of
    (@psks: SSID -> passphrase; the 4-way handshake, then its data
    protected), carries a little traffic, and drops and rejoins when
    deauthenticated. On a network it speaks IP (air_ip.Host, as its OS:
    DHCP, then its captive-portal check, a portal's form signed in with
    its user's email and password)"""

    def __init__(self, i, channel, psks=None, eaps=None, wpa3=(), probe=None):
        k = KINDS[i % len(KINDS)]
        self.name = f"sim-{i}"
        self.ident = bytes([0x06, 0x4f, 0x4d, 0, 0, i + 1])   # its stable MAC
        self.model, self.cat, self.sub = k["model"], k["cat"], k["sub"]
        self.os = k["os"]
        self.login = {"email": f"user{i}@air.test",
                      "password": f"user{i}-wifi"}
        self.ipv4 = None                        # its IP, on a network
        self.gtk, self.gtk_id = None, 0
        self.dbm, self.every = k["dbm"], k["every"]
        self.channel = channel
        self.band = 2 if channel > 14 else 1
        self.state = SCAN
        self.bssid = self.ssid = None
        self.seq = 0
        self.probe_mac = rand_mac()
        # a named network this client is looking for (a remembered SSID it probes
        # for by name and will join when it is offered open) — as a legacy or
        # misconfigured device reveals a preferred network, the thing Karma/MANA
        # (POMEGRANATE's `mana`) preys on. None = the modern wildcard probe.
        self.probe = probe.encode() if isinstance(probe, str) else probe
        self.hold = 0.0                         # no (re)join before this
        self.timer = random.uniform(0.2, 0.8)   # next thing of its own
        self.bgprobe = 0.0
        self.tx = []
        self.psks = {k.encode() if isinstance(k, str) else k: v
                     for k, v in (psks or {}).items()}
        self.pmk = self.ptk = self.tk = None
        self.pn = 0
        self.replay = -1                        # the AP's, as last answered
        # its WPA2-Enterprise networks: SSID -> its profile (method,
        # identity, password, outer identity, the CA it checks or None)
        self.eaps = {k.encode() if isinstance(k, str) else k: v
                     for k, v in (eaps or {}).items()}
        self.eap = self.sup = None
        self.started = False                    # (its EAPOL-Start sent)
        self.notes = []                         # (for the medium's log)
        # WPA3: its SAE with an AP, the AKM it joined with (2 PSK, 8 SAE),
        # management frames protected (PMF) and their IGTK; the networks it
        # keeps no WPA2 fallback for (@wpa3, or told Transition Disable)
        self.sae, self.akm, self.pmf, self.igtk = None, 2, False, None
        self.wpa3_only = {k.encode() if isinstance(k, str) else k
                          for k in wpa3}
        self.rsn = b""                          # its association's RSN
        self.said = set()                       # (what it noted once)

    def _seq(self):
        self.seq = (self.seq + 1) & 0xfff
        return self.seq

    def _emit(self, frame):
        self.tx.append((self.channel, self.band, self.dbm, frame))

    def _up(self, payload, da=None):
        """data up to its AP (for @da beyond it): protected once its keys
        are in"""
        f = data_up(self.bssid, self.ident, self._seq(), payload, da=da)
        if self.tk:
            self.pn += 1
            f = ccmp(self.tk, f, self.pn)
        self._emit(f)

    def _drop(self):
        self.state = SCAN
        self.bssid = self.ssid = None
        self.pmk = self.ptk = self.tk = None
        self.eap = self.sup = None
        self.ipv4, self.gtk = None, None
        self.sae, self.akm, self.pmf, self.igtk = None, 2, False, None

    def _online(self, now):
        """on its network (associated, keyed if it is secured): its traffic,
        a background scan now and then, and its IP (DHCP first)"""
        self.state = UP
        self.timer = now + random.uniform(0.3, 0.8)
        self.bgprobe = now + random.uniform(2.0, 4.0)
        self.ipv4 = ai.Host(self.ident, self.name, self.os, self.login)
        self.ipv4.due = now + random.uniform(0.1, 0.5)

    def _ip_out(self):
        """what its IP sends, up to its AP; what it did, noted"""
        for dst, etype, p in self.ipv4.out():
            self._up(SNAP + struct.pack("!H", etype) + p, da=dst)
        self.notes += self.ipv4.notes
        self.ipv4.notes.clear()

    def _down(self, f):
        """data from its AP, to it or to all: deciphered (under its PTK, or
        the GTK for a group frame), then its IP's (a marked frame of the
        AP's own, noted)"""
        a1, hl = bytes(f[4:10]), data_hdr(f)
        group = bool(a1[0] & 1)
        if f[1] & 0x40:
            if len(f) < hl + 16:
                return
            key = ((self.gtk if f[hl + 3] >> 6 == self.gtk_id else None)
                   if group else self.tk)
            f = ccmp(key, f, 0, False) if key else None
            if not f:
                return
            if not group and f[hl:hl + 8] == LLC_LOCAL:
                self.notes.append("deciphered from its AP: " +
                                  f[hl + 8:hl + 40].rstrip(b"\0")
                                  .decode(errors="replace"))
                return
        elif self.tk:                           # (secured: nothing clear)
            return
        sa = bytes(f[16:22])
        if self.ipv4 and sa != self.ident and f[hl:hl + 6] == SNAP:
            self.ipv4.receive(a1, sa, int.from_bytes(f[hl + 6:hl + 8], "big"),
                              f[hl + 8:])
            self._ip_out()

    def wps(self):
        return wps_elem(self.model, self.cat, self.sub)

    def next_due(self, now):
        due = self.timer
        if self.state == UP and self.ipv4:
            due = min(due, self.ipv4.next_due())
        return max(0.0, due - now)

    def tick(self, now):
        if self.state == UP and self.ipv4:
            self.ipv4.tick(now)
            self._ip_out()
        if now < self.timer:
            return
        if self.state == SCAN:                  # look around (fresh MAC)
            self.probe_mac = rand_mac()
            self._emit(probe_req(self.probe_mac, self._seq(), self.channel,
                                 ssid=self.probe or b"", wps=self.wps()))
            self.timer = now + random.uniform(1.5, 2.5)
        elif self.state == EAPING and not self.started:     # no request
            self.started = True                 # yet: an EAPOL-Start
            self._emit(data_up(self.bssid, self.ident, self._seq(),
                               LLC_EAPOL + ae.eapol(1), 7))
            self.timer = now + 4.0
        elif self.state in (AUTHING, ASSOCING, KEYING, EAPING):  # unanswered
            self._drop()
            self.timer = now + random.uniform(0.5, 1.5)
        elif self.state == UP:                  # traffic, a background scan
            self._up(payload(self.name))
            if random.random() < 0.5:
                self._up(payload(self.name))
            self.timer = now + self.every * random.uniform(0.8, 1.2)
            if now >= self.bgprobe:
                self._emit(probe_req(rand_mac(), self._seq(), self.channel,
                                     wps=self.wps()))
                self.bgprobe = now + random.uniform(4.0, 7.0)

    def hear(self, f, ch, dbm, now):
        if ch != self.channel or len(f) < 24:
            return
        t, sub = type_sub(f)
        a1, a2, _ = addrs(f)
        if t == 0 and sub in (8, 5):            # beacon / probe response
            if self.state != SCAN or now < self.hold:
                return
            ssid = ie_ssid(f[36:]) if len(f) >= 36 else None
            if not ssid:
                return
            self.eap, self.sae, self.akm = None, None, 2
            if net_open(f):
                if self.probe is not None and ssid != self.probe:
                    return          # a named-probing client joins only its network
                self.pmk = None
            elif net_sae(f) and ssid in self.psks:      # WPA3 offered: SAE
                self.pmk, self.akm = None, 8
            elif net_psk(f) and ssid in self.psks:      # (one it knows)
                if ssid in self.wpa3_only:      # (it keeps no WPA2 for it)
                    if ssid not in self.said:
                        self.said.add(ssid)
                        self.notes.append(
                            f"<{ssid.decode(errors='replace')}> offers WPA2 "
                            "only: not joined, it knows it as WPA3")
                    return
                self.pmk = ac.psk_pmk(self.psks[ssid], ssid)
            elif net_eap(f) and ssid in self.eaps:
                self.pmk, self.eap = None, self.eaps[ssid]
            else:
                return
            self.bssid, self.ssid, self.state = bytes(a2), ssid, AUTHING
            self.timer = now + 1.5              # a deadline to fall back
            if self.akm == 8:                   # SAE's commit first
                self.pmf = bool(rsn_caps(f[36:]) & MFPC)
                self.sae = sae.Sae(self.psks[ssid], self.ident, self.bssid)
                self._emit(auth_sae(self.bssid, self.ident, self.bssid,
                                    self._seq(), 1, 0, self.sae.commit()))
                return
            self._emit(auth(self.bssid, self.ident, self.bssid,
                            self._seq(), 1, 0))
        elif (t == 0 and sub == 11 and self.state == AUTHING and
              a1 == self.ident and a2 == self.bssid and len(f) >= 30):
            alg, aseq, status = struct.unpack_from("<HHH", f, 24)
            if alg == sae.SAE_ALG and self.sae:
                self._sae(aseq, status, f[30:], now)
            elif alg == 0 and aseq == 2 and status == 0:
                self._associate(now)
        elif (t == 0 and sub == 1 and self.state == ASSOCING and
              a1 == self.ident and a2 == self.bssid and len(f) >= 28):
            if struct.unpack_from("<HH", f, 24)[1] == 0:    # success
                self.hold, self.replay = 0.0, -1
                if self.pmk:                    # the 4-way handshake next
                    self.state, self.timer = KEYING, now + 3.0
                    return
                if self.eap:                    # EAP first (a Start if no
                    e = self.eap                # request comes)
                    self.sup = ae.Supplicant(e["method"], e["identity"],
                                             e["password"], e.get("outer"),
                                             e.get("validate"))
                    self.state, self.started = EAPING, False
                    self.timer = now + 1.0
                    return
                self._online(now)
        elif (t == 2 and self.state == KEYING and a1 == self.ident and
              a2 == self.bssid and not f[1] & 0x40 and
              f[data_hdr(f):data_hdr(f) + 8] == LLC_EAPOL):   # message 1, 3
            self._eapol(f[data_hdr(f) + 8:], now)
        elif (t == 2 and self.state == EAPING and a1 == self.ident and
              a2 == self.bssid and not f[1] & 0x40 and
              f[data_hdr(f):data_hdr(f) + 8] == LLC_EAPOL and
              len(f) >= data_hdr(f) + 16 and f[data_hdr(f) + 9] == 0):
            e = f[data_hdr(f) + 8:]             # an EAP packet: answered
            pkt = e[4:4 + int.from_bytes(e[2:4], "big")]
            out = self.sup.answer(pkt)
            if out is not None:
                self._emit(data_up(self.bssid, self.ident, self._seq(),
                                   LLC_EAPOL + ae.eapol(0, out), 7))
                self.timer = now + 4.0
            if self.sup.done:                   # its success: the keys next
                self.pmk = self.sup.msk[:32]
                self.state, self.timer = KEYING, now + 3.0
            elif self.sup.done is False:        # refused, or it refused
                self._drop()
                self.hold = now + random.uniform(2.0, 4.0)
                self.timer = self.hold
        elif (t == 2 and self.state == UP and a2 == self.bssid and
              f[1] & 3 == 2 and (a1 == self.ident or a1[0] & 1)):
            self._down(f)                       # its AP's, to it or to all
        elif t == 0 and sub in (10, 12):        # disassoc / deauth at us
            mine = a1 == self.ident or (a1 == BROADCAST and a2 == self.bssid)
            if self.state != SCAN and mine:
                if self.pmf and self.tk and not self._robust_ok(f):
                    if "pmf" not in self.said:  # (PMF: a forged one, as an
                        self.said.add("pmf")    # unprotected one must be)
                        self.notes.append("an unprotected "
                                          f"{'deauthentication' if sub == 12 else 'disassociation'}"
                                          " ignored: its management frames "
                                          "are protected (PMF)")
                    return
                self._drop()
                self.hold = now + random.uniform(1.0, 3.0)
                self.timer = self.hold          # a backoff, then look again

    def _associate(self, now):
        """its association request (its RSN element kept: message 2
        carries the same, as an authenticator checks)"""
        self.state = ASSOCING
        self.timer = now + 1.5
        self.rsn = (RSN_IE_SAE if self.akm == 8 else RSN_IE_EAP if self.eap
                    else RSN_IE if self.pmk else b"")
        # (no WPS element, as a phone's has none: Linux's AP takes one in an
        # association as a WPS enrolment, open network or not, and keeps the
        # client's port shut for EAP-WSC — no 4-way handshake, its data
        # dropped. Its probes carry it)
        self._emit(assoc_req(self.bssid, self.ident, self.ssid, self._seq(),
                             rsn=self.rsn))

    def _sae(self, aseq, status, body, now):
        """SAE, the client's half: the AP's commit taken (our confirm
        sent; asked for an anti-clogging token, our commit again with it),
        its confirm checked; then the association, the PMK SAE's"""
        if aseq == 1 and status == sae.ANTI_CLOGGING and len(body) > 2:
            self._emit(auth_sae(self.bssid, self.ident, self.bssid,
                                self._seq(), 1, 0,
                                self.sae.commit(body[2:])))
        elif aseq == 1 and status == 0 and self.sae.take_commit(body):
            self._emit(auth_sae(self.bssid, self.ident, self.bssid,
                                self._seq(), 2, 0, self.sae.confirm()))
        elif aseq == 2 and status == 0 and self.sae.take_confirm(body):
            self.pmk = self.sae.pmk
            self._associate(now)
        else:                                   # refused, or its confirm
            self.notes.append(f"SAE with {self.bssid.hex(':')} failed "
                              f"(status {status})")
            self._drop()
            self.hold = now + random.uniform(2.0, 4.0)
            self.timer = self.hold

    def _robust_ok(self, f):
        """a deauthentication or disassociation it takes with PMF: one
        protected under its PTK (CCMP), or to all under the IGTK (BIP:
        its MMIE's MIC good)"""
        if f[1] & 0x40:
            return not f[4] & 1 and self.tk is not None and \
                ccmp(self.tk, f, 0, False) is not None
        if f[4] & 1 and self.igtk and len(f) >= 44 and f[-18:-16] == \
                bytes([76, 16]):
            aad = bytes([f[0], f[1] & 0xc7]) + f[4:22]
            return hmac.compare_digest(
                sae.bip_mic(self.igtk, aad, f[24:-8] + bytes(8)), f[-8:])
        return False

    def _eapol(self, e, now):
        """the 4-way handshake, the supplicant's half: message 2 for a 1,
        4 for a 3 (its MIC good, its GTK unwrapped), then the keys in"""
        k = eapol_key_fields(e)
        if not k or k["replay"] <= self.replay:
            return                              # (a replay, or not a key)
        m = which_message(k["info"])
        akm = self.akm
        if m == 1:
            snonce = os.urandom(32)
            self.ptk = pair_keys(self.pmk, self.bssid, self.ident,
                                 k["nonce"], snonce, akm)
            self.replay = k["replay"]
            m2 = eapol_key(ki_ver(akm) | KI_PAIRWISE | KI_MIC, k["replay"],
                           snonce, self.rsn or RSN_IE, key_len=0)
            self._emit(data_up(self.bssid, self.ident, self._seq(),
                               LLC_EAPOL + mic_set(self.ptk[:16], m2, akm),
                               7))
        elif m == 3 and self.ptk and mic_good(self.ptk[:16], e, akm):
            kd = ac.aes_unwrap(self.ptk[16:32], k["data"])
            if kd is None:
                return                          # (its key data not ours)
            self.gtk, self.gtk_id = gtk_of(kd)  # (group frames under it)
            found = kdes(kd)
            ig = found.get(9)                   # the IGTK (PMF)
            if ig and len(ig) >= 24:
                self.igtk = ig[8:24]
            td = found.get(0x20)                # Transition Disable
            if akm == 8 and td and td[0] & 1 and \
                    self.ssid not in self.wpa3_only:
                self.wpa3_only.add(self.ssid)
                self.notes.append(f"<{self.ssid.decode(errors='replace')}> "
                                  "disables transition: WPA3 only for it now")
            self.replay = k["replay"]
            m4 = eapol_key(ki_ver(akm) | KI_PAIRWISE | KI_MIC | KI_SECURE,
                           k["replay"], bytes(32), key_len=0)
            self._emit(data_up(self.bssid, self.ident, self._seq(),
                               LLC_EAPOL + mic_set(self.ptk[:16], m4, akm),
                               7))
            self.tk, self.pn = self.ptk[32:48], 0
            self._online(now)

    def drain(self):
        tx, self.tx = self.tx, []
        return tx


# ------------------------------------------------------------- the medium
def describe(frame):
    """a short human label for an 802.11 frame, with its SSID if any"""
    if len(frame) < 10:
        return "runt"
    ftype, sub = type_sub(frame)
    if ftype == 0:                              # management
        names = {8: "beacon", 5: "probe-resp", 4: "probe-req",
                 11: "auth", 0: "assoc-req", 1: "assoc-resp",
                 12: "deauth", 10: "disassoc"}
        label = names.get(sub, f"mgmt-{sub}")
        if sub == 11 and len(frame) >= 30 and \
                struct.unpack_from("<H", frame, 24)[0] == sae.SAE_ALG:
            label = ("auth sae-commit" if struct.unpack_from("<H", frame, 26)[0]
                     == 1 else "auth sae-confirm")
        if frame[1] & 0x40:
            label += " (protected)"
        ssid = mgmt_ssid(frame, sub)
        if ssid is not None and sub in (8, 5) and len(frame) >= 36:
            akms = rsn_akms(frame[36:]) or set()
            kind = ("wpa3-transition" if {2, 8} <= akms else "wpa3"
                    if 8 in akms else "wpa2-eap" if 1 in akms else "wpa2"
                    if 2 in akms else "")
            return f"{label} {ssid}" + (f" {kind}" if kind else "")
        return f"{label} {ssid}" if ssid is not None else label
    if ftype == 1:
        return {11: "rts", 12: "cts", 13: "ack", 9: "block-ack"}.get(
            sub, f"ctrl-{sub}")
    hl = 26 if sub & 8 else 24
    if frame[1] & 0x40:
        return "data (protected)"
    if frame[hl:hl + 8] == LLC_EAPOL:
        e = frame[hl + 8:]
        if len(e) >= 2 and e[1] == 1:
            return "eapol-start"
        if len(e) >= 8 and e[1] == 0:
            f = ae.eap_fields(e[4:])
            if f:
                code = {1: "request", 2: "response", 3: "success",
                        4: "failure"}.get(f["code"], "?")
                kind = {1: "identity", 3: "nak", 21: "ttls", 25: "peap",
                        26: "mschapv2"}.get(f["type"], "")
                return f"eap {code} {kind}".rstrip()
        k = eapol_key_fields(e)
        return f"eapol-key M{which_message(k['info'])}" if k else "eapol"
    return "qos-data" if sub & 8 else "data"


def mgmt_ssid(frame, sub):
    """the SSID element of a beacon / probe, '' for the wildcard; else None"""
    if sub in (8, 5):                           # beacon, probe-resp
        ies = frame[36:]                        # after the 12-byte fixed body
    elif sub == 4:                              # probe-req
        ies = frame[24:]
    else:
        return None
    ssid = ie_ssid(ies)
    if ssid is None:
        return None
    return "<" + ssid.decode("ascii", "replace") + ">"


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


def enterprise_profiles(n):
    """the medium's enterprise clients: user<i>@air.test, PEAP, PEAP and
    EAP-TTLS in turn, the first of each three checking the medium's CA (a
    client that checks nothing is what an evil twin finds)"""
    ca = str(ae.certs()[0])
    return [dict(method=("peap", "peap", "ttls")[i % 3],
                 identity=f"user{i}@air.test", password=f"user{i}-pass",
                 outer="anonymous@air.test",
                 validate=ca if i % 3 == 0 else None) for i in range(n)]


def selftest():
    """the medium's own WPA2 network, its clients and their 4-way handshakes
    in this process, its time simulated, no device: each client with the
    passphrase keyed as its AP is and its data taken; one with another kept
    out; a capture of messages 1 and 2 checked with the passphrase, as a
    cracker would"""
    random.seed(3)
    ssid, psk = "POMEGRANATE-TEST", "pomegranate-test"
    ap = AP(TEST_BSSID, ssid, 6, security="wpa2", psk=psk)
    good = [Client(i, 6, {ssid: psk}) for i in range(3)]
    bad = Client(3, 6, {ssid: "not-the-passphrase"})
    parts, air = [ap] + good + [bad], []
    t = 0.0
    while t < 12.0:
        for p in parts:
            p.tick(t)
        for _ in range(16):
            pend = [(p, fr) for p in parts for fr in p.drain()]
            if not pend:
                break
            for p, (ch, _, dbm, f) in pend:
                air.append(f)
                for q in parts:
                    if q is not p:
                        q.hear(f, ch, dbm, t)
        t += 0.05
    ok = True

    def check(what, cond):
        nonlocal ok
        ok &= bool(cond)
        print(f"  {'ok  ' if cond else 'FAIL'}  {what}")
    check("each client with the passphrase completes the 4-way handshake, "
          "keyed as its AP is",
          all(c.state == UP and c.tk and ap.sa.get(c.ident, {}).get("tk") ==
              c.tk for c in good))
    check("... and the AP takes its protected data (CCMP, decrypted)",
          all(ap.ups.get(c.ident, 0) > 0 for c in good))
    check("a client with another passphrase is kept out (its message 2's "
          "MIC refused)", bad.state != UP and not bad.tk and
          not ap.sa.get(bad.ident, {}).get("tk"))
    m1 = m2 = None
    for f in air:
        if len(f) < 34 or f[1] & 0x40 or f[26:34] != LLC_EAPOL:
            continue
        k = eapol_key_fields(f[34:])
        a1, a2, _ = addrs(f)
        if which_message(k["info"]) == 1 and a1 == good[0].ident and not m1:
            m1 = k
        elif (which_message(k["info"]) == 2 and a2 == good[0].ident and m1
              and not m2 and k["replay"] == m1["replay"]):
            m2 = f[34:]
    crack = lambda pw: m1 and m2 and mic_good(ac.ptk(
        ac.psk_pmk(pw, ssid.encode()), TEST_BSSID, good[0].ident,
        m1["nonce"], eapol_key_fields(m2)["nonce"])[:16], m2)
    check("a capture of messages 1 and 2 is checked with the passphrase, as "
          "a cracker would, and not with another",
          crack(psk) and not crack("not-the-passphrase"))

    # WPA2-Enterprise: the medium's network, then an evil twin in its place
    def run(parts, t0, t1, heard=None):
        t = t0
        while t < t1:
            for p in parts:
                p.tick(t)
            for _ in range(32):
                pend = [(p, fr) for p in parts for fr in p.drain()]
                if not pend:
                    break
                for p, (ch, _, dbm, f) in pend:
                    if heard is not None:
                        heard.append(f)
                    for q in parts:
                        if q is not p:
                            q.hear(f, ch, dbm, t)
            t += 0.05
        return t
    corp = "CORP-AIR"
    prof = enterprise_profiles(3)
    ent = AP(TEST_BSSID, corp, 6, security="wpa2-eap",
             users={x["identity"]: x["password"] for x in prof})
    cl = [Client(i, 6, eaps={corp: prof[i]}) for i in range(3)]
    t = run([ent] + cl, 0.0, 15.0)
    check("WPA2-Enterprise: each client authenticates (PEAP with its server "
          "checked, PEAP unchecked, EAP-TTLS through a NAK), keyed from its "
          "MSK as its AP is",
          all(c.state == UP and c.tk and ent.sa.get(c.ident, {}).get("tk") ==
              c.tk for c in cl))
    twin = AP(b"\x02\xde\xad\xbe\xef\x01", corp, 6, security="wpa2-eap",
              cert=ae.twin_cert())
    for c in cl:                                # (deauthenticated, they look
        c.hear(deauth(BROADCAST, TEST_BSSID, TEST_BSSID, 0), 6, -40, t)
    run([twin] + cl, t, t + 20.0)               # again: the twin answers)
    users = {x["user"] for x in twin.captured}
    nt = next((x for x in twin.captured if "nt_response" in x), None)
    pw = next((x for x in twin.captured if "password" in x), None)
    check("an evil twin in its place (its own CA): the client that checks the "
          "server gives it nothing", prof[0]["identity"] not in users)
    check("... the PEAP client that does not gives its MS-CHAPv2 response, its "
          "password found from it offline",
          nt and nt["user"] == prof[1]["identity"] and ac.nt_response(
              nt["auth_challenge"], nt["peer_challenge"], nt["user"],
              prof[1]["password"]) == nt["nt_response"])
    check("... and the EAP-TTLS one its password itself",
          pw and pw["user"] == prof[2]["identity"] and
          pw["password"] == prof[2]["password"])

    # IP: an open network with the internet behind it, then a WPA2 one
    # behind a captive portal (Windows' DHCP answers broadcast: the GTK's)
    web = AP(TEST_BSSID, "AIR-CAFE", 6, ip="internet")
    cl = [Client(i, 6) for i in range(3)]
    run([web] + cl, 0.0, 20.0)
    check("IP on an open network: each client leases an address (DHCP), "
          "resolves its OS's check host and finds the internet (Android's "
          "generate_204, Windows' connecttest, Apple's hotspot-detect)",
          all(c.ipv4 and c.ipv4.found == "internet" for c in cl))
    hotel = AP(TEST_BSSID, "AIR-HOTEL", 6, security="wpa2", psk="hotel-pass",
               ip="portal")
    cl = [Client(i, 6, {"AIR-HOTEL": "hotel-pass"}) for i in range(3)]
    run([hotel] + cl, 0.0, 25.0)
    check("... on a WPA2 one behind a captive portal: each finds the portal, "
          "signs in with its email and password and is through, Windows' "
          "DHCP answers broadcast under the GTK",
          all(c.ipv4 and c.ipv4.found == "through" for c in cl) and
          {(x["email"], x["password"]) for x in hotel.net.captured} ==
          {(f"user{i}@air.test", f"user{i}-wifi") for i in range(3)} and
          any("broadcast" in n for n in hotel.notes))

    # WPA3: SAE, PMF; then a transition network, a WPA2-only twin of it
    w3 = AP(TEST_BSSID, "AIR-WPA3", 6, security="wpa3", psk="air-wpa3-pass")
    cl = [Client(i, 6, {"AIR-WPA3": "air-wpa3-pass"}) for i in range(3)]
    bad3 = Client(3, 6, {"AIR-WPA3": "not-the-password"})
    t = run([w3] + cl + [bad3], 0.0, 12.0)
    check("WPA3: each client runs SAE (commit, confirm), then AKM 8's 4-way "
          "handshake (KDF-SHA256, AES-CMAC), keyed as its AP is, PMF on and "
          "its IGTK the AP's",
          all(c.state == UP and c.akm == 8 and c.tk and c.pmf and
              w3.sa.get(c.ident, {}).get("tk") == c.tk and c.igtk == w3.igtk
              for c in cl))
    check("... one with another password is refused at SAE's confirm",
          bad3.state != UP and not w3.sa.get(bad3.ident))
    cl[0].hear(deauth(cl[0].ident, TEST_BSSID, TEST_BSSID, 0), 6, -40, t)
    good[0].hear(deauth(good[0].ident, TEST_BSSID, TEST_BSSID, 0), 6, -40, t)
    real = ccmp(w3.sa[cl[1].ident]["tk"],
                deauth(cl[1].ident, TEST_BSSID, TEST_BSSID, 0), 1)
    cl[1].hear(real, 6, -48, t)
    check("PMF: a forged deauthentication (unprotected) leaves a WPA3 client "
          "on, while a WPA2 one drops; one its AP protects (CCMP under its "
          "PTK) it takes", cl[0].state == UP and good[0].state == SCAN and
          cl[1].state == SCAN)
    home = AP(TEST_BSSID, "AIR-HOME", 6, security="wpa3-transition",
              psk="home-pass")
    cl = [Client(i, 6, {"AIR-HOME": "home-pass"},
                 wpa3=("AIR-HOME",) if i == 2 else ()) for i in range(3)]
    run([home] + cl, 0.0, 12.0)
    check("a transition network (WPA2 and WPA3): each client joins it with "
          "SAE", all(c.state == UP and c.akm == 8 for c in cl))
    twin_mac = b"\x02\xde\xad\xbe\xef\x02"
    twin = AP(twin_mac, "AIR-HOME", 6, security="wpa2", psk="a-guess")
    fresh = [Client(i, 6, {"AIR-HOME": "home-pass"},
                    wpa3=("AIR-HOME",) if i == 2 else ()) for i in range(3)]
    heard = []
    run([twin] + fresh, 0.0, 8.0, heard)
    m1 = m2 = None
    for f in heard:
        a1, a2, _ = addrs(f)
        if len(f) < 34 or f[1] & 0x40 or f[26:34] != LLC_EAPOL:
            continue
        k = eapol_key_fields(f[34:])
        if k and which_message(k["info"]) == 1 and a1 == fresh[0].ident:
            m1 = m1 or k
        elif k and which_message(k["info"]) == 2 and a2 == fresh[0].ident \
                and m1 and not m2:
            m2 = f[34:]
    cracked = m1 and m2 and mic_good(ac.ptk(
        ac.psk_pmk("home-pass", b"AIR-HOME"), twin_mac, fresh[0].ident,
        m1["nonce"], eapol_key_fields(m2)["nonce"])[:16], m2)
    joined = {bytes(addrs(f)[1]) for f in heard
              if type_sub(f) == (0, 0) and addrs(f)[0] == twin_mac}
    check("a downgrade: a WPA2-only twin of it (its name, no WPA3) gets "
          "the clients that keep a WPA2 fallback, their message 2 checked "
          "offline with the passphrase as a cracker would; the one that "
          "knows it as WPA3 does not join",
          bool(cracked) and fresh[0].ident in joined and
          fresh[2].ident not in joined)
    homet = AP(TEST_BSSID, "AIR-HOME", 6, security="wpa3-transition",
               psk="home-pass", td=True)
    cl = [Client(i, 6, {"AIR-HOME": "home-pass"}) for i in range(2)]
    t = run([homet] + cl, 0.0, 12.0)
    for c in cl:
        c._drop()                               # (gone, back later)
    heard = []
    run([AP(twin_mac, "AIR-HOME", 6, security="wpa2", psk="a-guess")] + cl,
        t, t + 6.0, heard)
    check("Transition Disable: told it in message 3, clients keep no WPA2 for "
          "the network after: the twin is not joined",
          all(b"AIR-HOME" in c.wpa3_only for c in cl) and
          not any(type_sub(f) == (0, 0) for f in heard))
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-n", "--name", action="append", dest="names",
                    metavar="NAME", help="a device (devices/NAME); "
                    "repeat for several; \"one\" unless told")
    ap.add_argument("--beacon-channel", type=int, default=6, metavar="CH",
                    help="the test network's channel (6 unless told)")
    ap.add_argument("--beacon-ssid", default="POMEGRANATE-TEST", metavar="S",
                    help="the test network's SSID")
    ap.add_argument("--beacon-security", default="open", metavar="S",
                    choices=("open", "wpa2", "wpa2-eap", "wpa3",
                             "wpa3-transition"),
                    help="the test network's security (open unless told; wpa2 "
                    "is WPA2-Personal: the 4-way handshake, data protected; "
                    "wpa2-eap WPA2-Enterprise: 802.1X, its EAP server's users "
                    "the clients, then the 4-way handshake; wpa3 "
                    "WPA3-Personal: SAE, PMF; wpa3-transition both)")
    ap.add_argument("--beacon-td", action="store_true",
                    help="with wpa3-transition: Transition Disable told to its "
                    "SAE clients (they keep no WPA2 for it after)")
    ap.add_argument("--beacon-psk", default="pomegranate-test", metavar="P",
                    help="its passphrase with wpa2 (pomegranate-test unless "
                    "told), which the clients know")
    ap.add_argument("--beacon-ip", default="internet", metavar="IP",
                    choices=("internet", "portal", "portal-api", "none"),
                    help="the network behind it (internet unless told: DHCP, "
                    "DNS, each OS's captive-portal check answered; portal: a "
                    "captive portal its clients sign in to; portal-api: one "
                    "that names its API in DHCP; none)")
    ap.add_argument("--clients", type=int, default=3, metavar="N",
                    help="simulated client devices (3 unless told); each "
                    "joins an open network on the channel, the medium's or "
                    "a device's own AP, or a WPA2 one it knows")
    ap.add_argument("--client-psk", action="append", default=[],
                    metavar="SSID=PASS",
                    help="a WPA2 network the clients know besides the "
                    "medium's own (a device's AP); repeat for several")
    ap.add_argument("--client-wpa3", action="append", default=[],
                    metavar="SSID=PASS",
                    help="a WPA3 network the clients know, and know as WPA3: "
                    "SAE, no WPA2 (a downgrade) for it; repeat for several")
    ap.add_argument("--client-eap", action="append", default=[],
                    metavar="SSID=METHOD:IDENTITY:PASSWORD[:novalidate]",
                    help="a WPA2-Enterprise network the clients know (a "
                    "device's AP, a twin): their method (peap, ttls, "
                    "mschapv2) and credentials; they check its server "
                    "against the medium's CA unless novalidate")
    ap.add_argument("--client-probe", action="append", default=[],
                    metavar="SSID",
                    help="a client that probes for a named network by name and "
                    "joins it when offered open — a legacy/misconfigured device "
                    "revealing a preferred SSID, what Karma/MANA preys on; "
                    "repeat for several")
    ap.add_argument("--no-clients", action="store_true",
                    help="no simulated clients")
    ap.add_argument("--no-beacon", action="store_true",
                    help="no test network of the medium's own")
    ap.add_argument("--quiet", action="store_true", help="log nothing")
    ap.add_argument("--selftest", action="store_true",
                    help="the medium's networks and clients in this "
                    "process, no device: their handshakes and IP checked")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    names = args.names or ["one"]

    psks = dict(kv.split("=", 1) for kv in args.client_psk if "=" in kv)
    wpa3 = dict(kv.split("=", 1) for kv in args.client_wpa3 if "=" in kv)
    psks.update(wpa3)
    if args.beacon_security in ("wpa2", "wpa3", "wpa3-transition") and \
            not args.no_beacon:
        psks.setdefault(args.beacon_ssid, args.beacon_psk)
    eap_given = {}
    for kv in args.client_eap:
        ssid, _, spec = kv.partition("=")
        w = spec.split(":")
        if len(w) >= 3:
            eap_given[ssid] = dict(method=w[0], identity=w[1], password=w[2],
                                   outer="anonymous@" + w[1].split("@")[-1],
                                   validate=None if w[3:4] == ["novalidate"]
                                   else str(ae.certs()[0]))
    n = 0 if args.no_clients else max(0, args.clients)
    own = (enterprise_profiles(n) if args.beacon_security == "wpa2-eap"
           and not args.no_beacon else [None] * n)
    parts = []
    if not args.no_beacon:
        parts.append(AP(TEST_BSSID, args.beacon_ssid, args.beacon_channel,
                        security=args.beacon_security, psk=args.beacon_psk,
                        users={p["identity"]: p["password"]
                               for p in own if p},
                        ip=None if args.beacon_ip == "none" else
                        args.beacon_ip, td=args.beacon_td))
    for i in range(n):
        eaps = dict(eap_given)
        if own[i]:
            eaps.setdefault(args.beacon_ssid, own[i])
        # (on the medium's own transition network the third of each three
        # keeps no WPA2 for it: the others are what a downgrade finds)
        own3 = ({args.beacon_ssid} if args.beacon_security ==
                "wpa3-transition" and not args.no_beacon and i % 3 == 2
                else set())
        parts.append(Client(i, args.beacon_channel, psks, eaps,
                            set(wpa3) | own3))
    for j, pssid in enumerate(args.client_probe):       # named-probing clients
        parts.append(Client(n + j, args.beacon_channel, probe=pssid))

    sel = selectors.DefaultSelector()
    socks = {}                                  # name -> socket
    bufs = {}                                   # name -> bytes
    for name in names:
        s = connect(name)
        socks[name] = s
        bufs[name] = b""
        sel.register(s, selectors.EVENT_READ, name)
    if not args.quiet:
        bits = []
        if not args.no_beacon:
            sec = ("" if args.beacon_security == "open"
                   else f" ({args.beacon_security})")
            bits.append(f"beaconing <{args.beacon_ssid}>{sec} on channel "
                        f"{args.beacon_channel}")
        nclients = sum(isinstance(p, Client) for p in parts)
        if nclients:
            bits.append(f"{nclients} client{'s' if nclients != 1 else ''} "
                        f"on channel {args.beacon_channel}")
        what = ", ".join(bits) or "the bare relay"
        print(f"wifi_air: the medium for {', '.join(names)}; {what}",
              flush=True)

    def log(src, inner):
        if args.quiet:
            return
        try:
            frame = bytes.fromhex(inner.get("payload", ""))
        except ValueError:
            frame = b""
        print(f"  {src:>8} ch{inner.get('ch', '?'):<3} "
              f"{inner.get('dbm', '?')} dBm  {describe(frame)}", flush=True)

    def emit(src, ch, band, dbm, frame, now):
        """@src put @frame on @ch: every other device on it hears it, as do
        the medium's own participants"""
        inner = {"ch": ch, "band": band, "dbm": dbm, "payload": frame.hex()}
        line = (json.dumps({"rx": inner}) + "\n").encode()
        for nm, s in socks.items():
            if nm != src:
                try:
                    s.sendall(line)
                except OSError:
                    pass
        for p in parts:
            if p is not src:
                p.hear(frame, ch, dbm, now)
        log(src if isinstance(src, str) else src.name, inner)

    def pump(now):
        """deliver everything the participants have queued, and whatever that
        makes them answer, until the air is quiet"""
        for _ in range(16):
            pend = [(p, fr) for p in parts for fr in p.drain()]
            if not pend:
                return
            for p, (ch, band, dbm, frame) in pend:
                emit(p, ch, band, dbm, frame, now)

    while True:
        now = time.monotonic()
        timeout = None
        if parts:
            timeout = min((p.next_due(now) for p in parts), default=None)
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
                if not isinstance(inner, dict):
                    continue
                try:
                    frame = bytes.fromhex(inner.get("payload", ""))
                except ValueError:
                    continue
                emit(name, inner.get("ch", 0), inner.get("band", 1),
                     inner.get("dbm", -40), frame, now)
        now = time.monotonic()
        for p in parts:
            p.tick(now)
        pump(now)
        for p in parts:                         # (what they note)
            for note in getattr(p, "notes", ()):
                if not args.quiet:
                    print(f"  {p.name:>8} note: {note}", flush=True)
            if getattr(p, "notes", None):
                p.notes.clear()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
