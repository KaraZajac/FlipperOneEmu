#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""WPA3-Personal for the shared Wi-Fi air (scripts/wifi_air.py): SAE, the
simultaneous authentication of equals (IEEE 802.11-2020 12.4; RFC 7664's
dragonfly), over NIST P-256 (group 19), its password element found by
hunting and pecking; and AKM 8's 4-way handshake pieces: the PTK by
KDF-SHA256, the EAPOL-Key MIC by AES-CMAC (RFC 4493), and BIP's.

    python3 scripts/air_sae.py      its self-test: AES-CMAC's published
                                    vectors, the curve, two parties agreeing

Pure Python, standard library only (air_crypto's AES).
"""
import hashlib
import hmac
import os
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import air_crypto as ac                 # noqa: E402

# NIST P-256 (FIPS 186-4 D.1.2.3): y^2 = x^3 - 3x + b over GF(P), order N
P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffff
A = P - 3
B = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551
G = (0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296,
     0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5)
GROUP = 19
SAE_ALG = 3                             # its authentication algorithm
ANTI_CLOGGING = 76                      # a commit's status: a token wanted


# ------------------------------------------------------------- the curve
def on_curve(pt):
    x, y = pt
    return 0 <= x < P and 0 <= y < P and \
        (y * y - (x * x * x + A * x + B)) % P == 0


def add(p1, p2):
    """two points' sum (None: the point at infinity)"""
    if p1 is None:
        return p2
    if p2 is None:
        return p1
    (x1, y1), (x2, y2) = p1, p2
    if x1 == x2:
        if (y1 + y2) % P == 0:
            return None
        lam = (3 * x1 * x1 + A) * pow(2 * y1, -1, P) % P
    else:
        lam = (y2 - y1) * pow(x2 - x1, -1, P) % P
    x3 = (lam * lam - x1 - x2) % P
    return x3, (lam * (x1 - x3) - y1) % P


def mul(k, pt):
    """@k times @pt"""
    out = None
    while k:
        if k & 1:
            out = add(out, pt)
        pt = add(pt, pt)
        k >>= 1
    return out


def neg(pt):
    return None if pt is None else (pt[0], -pt[1] % P)


def octets(pt):
    """a point as SAE puts it: x then y, 32 octets each"""
    return pt[0].to_bytes(32, "big") + pt[1].to_bytes(32, "big")


# ------------------------------------------------------------- SAE
def kdf(key, label, context, bits):
    """802.11's KDF-Hash-Length with SHA-256 (12.7.1.7.2): HMAC-SHA256
    (@key, i || @label || @context || Length), i and Length 16 bits, LE"""
    out, i = b"", 1
    while len(out) * 8 < bits:
        out += hmac.new(key, struct.pack("<H", i) + label + context +
                        struct.pack("<H", bits), hashlib.sha256).digest()
        i += 1
    return out[:(bits + 7) // 8]


def pwe(password, mac1, mac2):
    """the password element, by hunting and pecking (12.4.4.2.2): for
    counter 1 on, a seed of HMAC-SHA256(the larger MAC || the smaller,
    password || counter), a value from it below P that is a curve's x, its
    y of the seed's parity; the first found (all 40 tried, as the standard
    has it, so no timing tells which)"""
    key = max(mac1, mac2) + min(mac1, mac2)
    found, prime = None, P.to_bytes(32, "big")
    for counter in range(1, 41):
        seed = hmac.new(key, password + bytes([counter]),
                        hashlib.sha256).digest()
        x = int.from_bytes(kdf(seed, b"SAE Hunting and Pecking", prime, 256),
                           "big")
        if x >= P:
            continue
        y2 = (x * x * x + A * x + B) % P
        if pow(y2, (P - 1) // 2, P) != 1:      # (no y: not a residue)
            continue
        if found is None:
            y = pow(y2, (P + 1) // 4, P)
            if y & 1 != seed[-1] & 1:
                y = P - y
            found = (x, y)
    return found


def _rand():
    return int.from_bytes(os.urandom(40), "big") % N


class Sae:
    """one party's SAE with a peer: @password (bytes), its own MAC and the
    peer's. commit() and confirm() give its frames' bodies; take_commit()
    and take_confirm() check the peer's. Then pmk, pmkid"""

    def __init__(self, password, own, peer):
        if isinstance(password, str):
            password = password.encode()
        self.pwe = pwe(password, own, peer)
        while True:
            self.rand, mask = _rand(), _rand()
            self.scalar = (self.rand + mask) % N
            if self.rand > 1 and mask > 1 and self.scalar > 1:
                break
        self.element = neg(mul(mask, self.pwe))
        self.send_confirm = 0
        self.peer_scalar = self.peer_element = None
        self.kck = self.pmk = self.pmkid = None

    def commit(self, token=b""):
        """a commit's body (after the authentication frame's fixed
        fields): its group, an anti-clogging token if asked for, its scalar
        and element"""
        return (struct.pack("<H", GROUP) + token +
                self.scalar.to_bytes(32, "big") + octets(self.element))

    def take_commit(self, body):
        """the peer's commit: True if it is good (its group ours, its scalar
        in range, its element on the curve and not our own reflected), its
        keys then derived"""
        if len(body) < 98 or struct.unpack_from("<H", body)[0] != GROUP:
            return False
        b = body[-96:]                          # (past any token)
        s = int.from_bytes(b[:32], "big")
        e = (int.from_bytes(b[32:64], "big"), int.from_bytes(b[64:], "big"))
        if not 1 < s < N or not on_curve(e) or \
                (s == self.scalar and e == self.element):
            return False
        k = mul(self.rand, add(mul(s, self.pwe), e))
        if k is None:
            return False
        self.peer_scalar, self.peer_element = s, e
        keyseed = hmac.new(bytes(32), k[0].to_bytes(32, "big"),
                           hashlib.sha256).digest()
        ctx = ((self.scalar + s) % N).to_bytes(32, "big")
        kp = kdf(keyseed, b"SAE KCK and PMK", ctx, 512)
        self.kck, self.pmk, self.pmkid = kp[:32], kp[32:], ctx[:16]
        return True

    def _cn(self, sc, s1, e1, s2, e2):
        return hmac.new(self.kck, struct.pack("<H", sc) +
                        s1.to_bytes(32, "big") + octets(e1) +
                        s2.to_bytes(32, "big") + octets(e2),
                        hashlib.sha256).digest()

    def confirm(self):
        """a confirm's body: its send-confirm counter, then CN(KCK, it, our
        scalar and element, the peer's)"""
        self.send_confirm = min(self.send_confirm + 1, 0xffff)
        return struct.pack("<H", self.send_confirm) + self._cn(
            self.send_confirm, self.scalar, self.element, self.peer_scalar,
            self.peer_element)

    def take_confirm(self, body):
        """the peer's confirm: True if it proves the same password"""
        if len(body) < 34 or self.kck is None:
            return False
        sc = struct.unpack_from("<H", body)[0]
        want = self._cn(sc, self.peer_scalar, self.peer_element, self.scalar,
                        self.element)
        return hmac.compare_digest(body[2:34], want)


# ------------------------------------------------------------- AKM 8's keys
def cmac(key, msg):
    """AES-CMAC (RFC 4493)"""
    aes = ac.AES(key)

    def dbl(b):
        n = int.from_bytes(b, "big") << 1
        if n >> 128:
            n = (n & (1 << 128) - 1) ^ 0x87
        return n.to_bytes(16, "big")

    k1 = dbl(aes.encrypt(bytes(16)))
    k2 = dbl(k1)
    blocks = [msg[i:i + 16] for i in range(0, len(msg), 16)] or [b""]
    last = blocks[-1]
    if len(last) == 16:
        last = bytes(a ^ b for a, b in zip(last, k1))
    else:
        last = bytes(a ^ b for a, b in
                     zip(last + b"\x80" + bytes(15 - len(last)), k2))
    x = bytes(16)
    for blk in blocks[:-1] + [last]:
        x = aes.encrypt(bytes(a ^ b for a, b in zip(x, blk)))
    return x


def ptk(pmk, aa, spa, anonce, snonce):
    """AKM 8's PTK (12.7.1.3): KDF-SHA256-384(PMK, "Pairwise key
    expansion", the MACs low then high, the nonces low then high): its KCK,
    KEK, TK"""
    return kdf(pmk, b"Pairwise key expansion",
               min(aa, spa) + max(aa, spa) + min(anonce, snonce) +
               max(anonce, snonce), 384)


def eapol_mic(kck, frame):
    """AKM 8's EAPOL-Key MIC: AES-128-CMAC over the frame, its MIC field
    zero"""
    return cmac(kck, frame)


def bip_mic(igtk, aad, body):
    """BIP-CMAC-128's MIC (12.5.4): AES-CMAC over the AAD (frame control
    masked, the three addresses) and the body (its MMIE's MIC zero), the
    first 8 octets"""
    return cmac(igtk, aad + body)[:8]


# ------------------------------------------------------------- self-test
def selftest():
    ok = True

    def check(what, cond):
        nonlocal ok
        ok &= bool(cond)
        print(f"  {'ok  ' if cond else 'FAIL'}  {what}")

    k = bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c")
    m = bytes.fromhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac4"
                      "5af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad"
                      "2b417be66c3710")
    check("AES-CMAC: RFC 4493's examples (0, 16, 40 and 64 octets)",
          cmac(k, b"").hex() == "bb1d6929e95937287fa37d129b756746" and
          cmac(k, m[:16]).hex() == "070a16b46b4d4144f79bdd9dd04a287c" and
          cmac(k, m[:40]).hex() == "dfa66747de9ae63030ca32611497c827" and
          cmac(k, m).hex() == "51f0bebf7e3b9d92fc49741779363cfe")
    check("P-256: G on the curve, N times G the point at infinity",
          on_curve(G) and mul(N, G) is None and mul(N - 1, G) == neg(G))
    a, b = b"\x02\x00\x00\x50\x4f\x4d", b"\x06\x4f\x4d\x00\x00\x01"
    s1, s2 = Sae("pomegranate-wpa3", a, b), Sae("pomegranate-wpa3", b, a)
    check("hunting and pecking: both find the same password element, on the "
          "curve", s1.pwe == s2.pwe and on_curve(s1.pwe))
    c1, c2 = s1.commit(), s2.commit()
    good = s1.take_commit(c2) and s2.take_commit(c1)
    check("two parties with the password: their commits taken, their "
          "confirms each other's, the same PMK and PMKID",
          good and s2.take_confirm(s1.confirm()) and
          s1.take_confirm(s2.confirm()) and s1.pmk == s2.pmk and
          s1.pmkid == s2.pmkid and len(s1.pmk) == 32)
    s3 = Sae("not-the-password", b, a)
    s4 = Sae("pomegranate-wpa3", a, b)
    s3.take_commit(s4.commit())
    s4.take_commit(s3.commit())
    check("... with another password: each refuses the other's confirm",
          not s4.take_confirm(s3.confirm()) and
          not s3.take_confirm(s4.confirm()))
    check("... and its own commit sent back to it (a reflection) refused",
          not s1.take_commit(s1.commit()))
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(selftest())
