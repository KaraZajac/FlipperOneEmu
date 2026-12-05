#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The ciphers and hashes the shared Wi-Fi air's own participants need that
Python's standard library does not have: AES (FIPS-197) and its key wrap (RFC
3394), CCM for CCMP (RFC 3610, IEEE 802.11's use of it), MD4 (RFC 1320) and
DES (FIPS 46-3) for MS-CHAPv2 (RFC 2759) and its keys (RFC 3079), and
802.11's PRF and EAPOL-Key MIC. Pure Python, slow, and for the emulator's
test air only: a few frames a second.

    python3 scripts/air_crypto.py      checks each against published vectors
"""
import hashlib
import hmac
import struct


# ------------------------------------------------------------------- AES
def _make_sbox():
    """AES's S-box and its inverse, generated (the multiplicative inverse in
    GF(2^8) and the affine map) rather than typed"""
    sbox, inv = [0] * 256, [0] * 256
    p = q = 1
    while True:
        p = (p ^ (p << 1) ^ (0x1b if p & 0x80 else 0)) & 0xff   # p * 3
        q ^= q << 1                                             # q / 3
        q ^= q << 2
        q ^= q << 4
        q &= 0xff
        if q & 0x80:
            q ^= 0x09
        x = q ^ ((q << 1 | q >> 7) & 0xff) ^ ((q << 2 | q >> 6) & 0xff) \
            ^ ((q << 3 | q >> 5) & 0xff) ^ ((q << 4 | q >> 4) & 0xff)
        sbox[p] = x ^ 0x63
        if p == 1:
            break
    sbox[0] = 0x63
    for i, v in enumerate(sbox):
        inv[v] = i
    return sbox, inv


SBOX, INV_SBOX = _make_sbox()


def _xt(a):
    return ((a << 1) ^ 0x1b) & 0xff if a & 0x80 else a << 1


def _mul(a, b):
    r = 0
    while b:
        if b & 1:
            r ^= a
        a, b = _xt(a), b >> 1
    return r


# the round's columns as tables: a byte's S-box value times the MixColumns
# coefficients (and the inverse's for decryption)
_TE = [[_mul(s, c) for s in SBOX] for c in (2, 3, 1)]
_TD = [[_mul(v, c) for v in range(256)] for c in (14, 11, 13, 9)]


class AES:
    """AES-128/192/256: one 16-byte block at a time"""

    def __init__(self, key):
        if len(key) not in (16, 24, 32):
            raise ValueError("AES: a 16, 24 or 32-byte key")
        nk = len(key) // 4
        self.nr = nk + 6
        w = [list(key[4 * i:4 * i + 4]) for i in range(nk)]
        rcon = 1
        for i in range(nk, 4 * (self.nr + 1)):
            t = list(w[i - 1])
            if i % nk == 0:
                t = [SBOX[b] for b in t[1:] + t[:1]]
                t[0] ^= rcon
                rcon = _xt(rcon)
            elif nk > 6 and i % nk == 4:
                t = [SBOX[b] for b in t]
            w.append([a ^ b for a, b in zip(w[i - nk], t)])
        self.rk = [sum(w[4 * r:4 * r + 4], []) for r in range(self.nr + 1)]

    def encrypt(self, block):
        s = [b ^ k for b, k in zip(block, self.rk[0])]
        e2, e3, e1 = _TE
        for r in range(1, self.nr + 1):
            t = [SBOX[s[(i + 4 * (i % 4)) % 16]] for i in range(16)]  # S, shift
            if r < self.nr:                     # MixColumns
                m = []
                for c in range(4):
                    a0, a1, a2, a3 = t[4 * c:4 * c + 4]
                    m += [_xt(a0) ^ _xt(a1) ^ a1 ^ a2 ^ a3,
                          a0 ^ _xt(a1) ^ _xt(a2) ^ a2 ^ a3,
                          a0 ^ a1 ^ _xt(a2) ^ _xt(a3) ^ a3,
                          _xt(a0) ^ a0 ^ a1 ^ a2 ^ _xt(a3)]
                t = m
            s = [b ^ k for b, k in zip(t, self.rk[r])]
        return bytes(s)

    def decrypt(self, block):
        s = [b ^ k for b, k in zip(block, self.rk[self.nr])]
        d14, d11, d13, d9 = _TD
        for r in range(self.nr - 1, -1, -1):
            t = [INV_SBOX[s[(i - 4 * (i % 4)) % 16]] for i in range(16)]
            t = [b ^ k for b, k in zip(t, self.rk[r])]
            if r > 0:                           # InvMixColumns
                m = []
                for c in range(4):
                    a0, a1, a2, a3 = t[4 * c:4 * c + 4]
                    m += [d14[a0] ^ d11[a1] ^ d13[a2] ^ d9[a3],
                          d9[a0] ^ d14[a1] ^ d11[a2] ^ d13[a3],
                          d13[a0] ^ d9[a1] ^ d14[a2] ^ d11[a3],
                          d11[a0] ^ d13[a1] ^ d9[a2] ^ d14[a3]]
                t = m
            s = t
        return bytes(s)


def aes_wrap(kek, plain):
    """RFC 3394's key wrap of @plain (a multiple of 8 bytes) under @kek"""
    aes, n = AES(kek), len(plain) // 8
    a, r = b"\xa6" * 8, [plain[8 * i:8 * i + 8] for i in range(n)]
    for j in range(6):
        for i in range(n):
            b = aes.encrypt(a + r[i])
            t = n * j + i + 1
            a = (int.from_bytes(b[:8], "big") ^ t).to_bytes(8, "big")
            r[i] = b[8:]
    return a + b"".join(r)


def aes_unwrap(kek, wrapped):
    """RFC 3394's unwrap: the key, or None if its integrity check fails"""
    aes, n = AES(kek), len(wrapped) // 8 - 1
    a, r = wrapped[:8], [wrapped[8 * (i + 1):8 * (i + 2)] for i in range(n)]
    for j in range(5, -1, -1):
        for i in range(n - 1, -1, -1):
            t = n * j + i + 1
            b = aes.decrypt((int.from_bytes(a, "big") ^ t).to_bytes(8, "big")
                            + r[i])
            a, r[i] = b[:8], b[8:]
    return b"".join(r) if a == b"\xa6" * 8 else None


def ccm(key, nonce, aad, data, encrypt=True, mic_len=8):
    """AES-CCM (RFC 3610) with a 13-byte nonce (L = 2), as CCMP: the data
    encrypted and its MIC appended, or (encrypt=False) the data decrypted
    with its MIC checked: None if it does not match"""
    aes = AES(key)
    if not encrypt:
        data, mic = data[:-mic_len], data[-mic_len:]
    n = len(data)

    def ctr(i):
        return aes.encrypt(bytes([1]) + nonce + i.to_bytes(2, "big"))

    out = bytearray()
    for i in range(0, n, 16):
        ks = ctr(i // 16 + 1)
        out += bytes(a ^ b for a, b in zip(data[i:i + 16], ks))
    plain = bytes(data if encrypt else out)
    # the MIC: CBC-MAC over B0, the AAD (its length first), the plaintext
    flags = 0x40 | ((mic_len - 2) // 2) << 3 | 1
    blocks = bytes([flags]) + nonce + n.to_bytes(2, "big")
    a = len(aad).to_bytes(2, "big") + aad
    blocks += a + bytes(-len(a) % 16)
    blocks += plain + bytes(-n % 16)
    x = bytes(16)
    for i in range(0, len(blocks), 16):
        x = aes.encrypt(bytes(p ^ q for p, q in zip(x, blocks[i:i + 16])))
    tag = bytes(p ^ q for p, q in zip(x[:mic_len], ctr(0)))
    if encrypt:
        return bytes(out) + tag
    return plain if hmac.compare_digest(tag, mic) else None


# ------------------------------------------------------------------- MD4
def md4(msg):
    """RFC 1320's MD4 (MS-CHAPv2's NT hash; OpenSSL may not offer it)"""
    def f(x, y, z):
        return (x & y) | (~x & z)

    def g(x, y, z):
        return (x & y) | (x & z) | (y & z)

    def h(x, y, z):
        return x ^ y ^ z

    def rotl(x, s):
        x &= 0xffffffff
        return ((x << s) | (x >> (32 - s))) & 0xffffffff

    n = len(msg)
    msg += b"\x80" + bytes(-(n + 9) % 64) + struct.pack("<Q", n * 8)
    a, b, c, d = 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476
    for off in range(0, len(msg), 64):
        x = struct.unpack("<16I", msg[off:off + 64])
        aa, bb, cc, dd = a, b, c, d
        for i in range(16):
            k, s = i, (3, 7, 11, 19)[i % 4]
            a, b, c, d = d, rotl(a + f(b, c, d) + x[k], s), b, c
        for i in range(16):
            k, s = (i % 4) * 4 + i // 4, (3, 5, 9, 13)[i % 4]
            a, b, c, d = d, rotl(a + g(b, c, d) + x[k] + 0x5a827999, s), b, c
        for i in range(16):
            k = (0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15)[i]
            s = (3, 9, 11, 15)[i % 4]
            a, b, c, d = d, rotl(a + h(b, c, d) + x[k] + 0x6ed9eba1, s), b, c
        a, b = (a + aa) & 0xffffffff, (b + bb) & 0xffffffff
        c, d = (c + cc) & 0xffffffff, (d + dd) & 0xffffffff
    return struct.pack("<4I", a, b, c, d)


# ------------------------------------------------------------------- DES
_IP = [58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4,
       62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
       57, 49, 41, 33, 25, 17, 9, 1, 59, 51, 43, 35, 27, 19, 11, 3,
       61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7]
_FP = [_IP.index(i) + 1 for i in range(1, 65)]
_E = [32, 1, 2, 3, 4, 5, 4, 5, 6, 7, 8, 9, 8, 9, 10, 11, 12, 13,
      12, 13, 14, 15, 16, 17, 16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25,
      24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1]
_P = [16, 7, 20, 21, 29, 12, 28, 17, 1, 15, 23, 26, 5, 18, 31, 10,
      2, 8, 24, 14, 32, 27, 3, 9, 19, 13, 30, 6, 22, 11, 4, 25]
_PC1 = [57, 49, 41, 33, 25, 17, 9, 1, 58, 50, 42, 34, 26, 18,
        10, 2, 59, 51, 43, 35, 27, 19, 11, 3, 60, 52, 44, 36,
        63, 55, 47, 39, 31, 23, 15, 7, 62, 54, 46, 38, 30, 22,
        14, 6, 61, 53, 45, 37, 29, 21, 13, 5, 28, 20, 12, 4]
_PC2 = [14, 17, 11, 24, 1, 5, 3, 28, 15, 6, 21, 10, 23, 19, 12, 4,
        26, 8, 16, 7, 27, 20, 13, 2, 41, 52, 31, 37, 47, 55, 30, 40,
        51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32]
_SHIFTS = [1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1]
_S = [
    [14, 4, 13, 1, 2, 15, 11, 8, 3, 10, 6, 12, 5, 9, 0, 7,
     0, 15, 7, 4, 14, 2, 13, 1, 10, 6, 12, 11, 9, 5, 3, 8,
     4, 1, 14, 8, 13, 6, 2, 11, 15, 12, 9, 7, 3, 10, 5, 0,
     15, 12, 8, 2, 4, 9, 1, 7, 5, 11, 3, 14, 10, 0, 6, 13],
    [15, 1, 8, 14, 6, 11, 3, 4, 9, 7, 2, 13, 12, 0, 5, 10,
     3, 13, 4, 7, 15, 2, 8, 14, 12, 0, 1, 10, 6, 9, 11, 5,
     0, 14, 7, 11, 10, 4, 13, 1, 5, 8, 12, 6, 9, 3, 2, 15,
     13, 8, 10, 1, 3, 15, 4, 2, 11, 6, 7, 12, 0, 5, 14, 9],
    [10, 0, 9, 14, 6, 3, 15, 5, 1, 13, 12, 7, 11, 4, 2, 8,
     13, 7, 0, 9, 3, 4, 6, 10, 2, 8, 5, 14, 12, 11, 15, 1,
     13, 6, 4, 9, 8, 15, 3, 0, 11, 1, 2, 12, 5, 10, 14, 7,
     1, 10, 13, 0, 6, 9, 8, 7, 4, 15, 14, 3, 11, 5, 2, 12],
    [7, 13, 14, 3, 0, 6, 9, 10, 1, 2, 8, 5, 11, 12, 4, 15,
     13, 8, 11, 5, 6, 15, 0, 3, 4, 7, 2, 12, 1, 10, 14, 9,
     10, 6, 9, 0, 12, 11, 7, 13, 15, 1, 3, 14, 5, 2, 8, 4,
     3, 15, 0, 6, 10, 1, 13, 8, 9, 4, 5, 11, 12, 7, 2, 14],
    [2, 12, 4, 1, 7, 10, 11, 6, 8, 5, 3, 15, 13, 0, 14, 9,
     14, 11, 2, 12, 4, 7, 13, 1, 5, 0, 15, 10, 3, 9, 8, 6,
     4, 2, 1, 11, 10, 13, 7, 8, 15, 9, 12, 5, 6, 3, 0, 14,
     11, 8, 12, 7, 1, 14, 2, 13, 6, 15, 0, 9, 10, 4, 5, 3],
    [12, 1, 10, 15, 9, 2, 6, 8, 0, 13, 3, 4, 14, 7, 5, 11,
     10, 15, 4, 2, 7, 12, 9, 5, 6, 1, 13, 14, 0, 11, 3, 8,
     9, 14, 15, 5, 2, 8, 12, 3, 7, 0, 4, 10, 1, 13, 11, 6,
     4, 3, 2, 12, 9, 5, 15, 10, 11, 14, 1, 7, 6, 0, 8, 13],
    [4, 11, 2, 14, 15, 0, 8, 13, 3, 12, 9, 7, 5, 10, 6, 1,
     13, 0, 11, 7, 4, 9, 1, 10, 14, 3, 5, 12, 2, 15, 8, 6,
     1, 4, 11, 13, 12, 3, 7, 14, 10, 15, 6, 8, 0, 5, 9, 2,
     6, 11, 13, 8, 1, 4, 10, 7, 9, 5, 0, 15, 14, 2, 3, 12],
    [13, 2, 8, 4, 6, 15, 11, 1, 10, 9, 3, 14, 5, 0, 12, 7,
     1, 15, 13, 8, 10, 3, 7, 4, 12, 5, 6, 11, 0, 14, 9, 2,
     7, 11, 4, 1, 9, 12, 14, 2, 0, 6, 10, 13, 15, 3, 5, 8,
     2, 1, 14, 7, 4, 10, 8, 13, 15, 12, 9, 0, 3, 5, 6, 11],
]


def _perm(v, table, width):
    """the bits of @v (@width of them, the first the most significant) as
    @table picks them"""
    out = 0
    for p in table:
        out = (out << 1) | ((v >> (width - p)) & 1)
    return out


def des_encrypt(key8, block8):
    """DES (FIPS 46-3) of one 8-byte block under an 8-byte key"""
    k = _perm(int.from_bytes(key8, "big"), _PC1, 64)
    c, d = k >> 28, k & 0xfffffff
    subkeys = []
    for s in _SHIFTS:
        c = ((c << s) | (c >> (28 - s))) & 0xfffffff
        d = ((d << s) | (d >> (28 - s))) & 0xfffffff
        subkeys.append(_perm((c << 28) | d, _PC2, 56))
    v = _perm(int.from_bytes(block8, "big"), _IP, 64)
    left, right = v >> 32, v & 0xffffffff
    for sk in subkeys:
        x = _perm(right, _E, 32) ^ sk
        f = 0
        for i in range(8):
            six = (x >> (42 - 6 * i)) & 0x3f
            row, col = (six & 0x20) >> 4 | (six & 1), (six >> 1) & 0xf
            f = (f << 4) | _S[i][row * 16 + col]
        left, right = right, left ^ _perm(f, _P, 32)
    return _perm((right << 32) | left, _FP, 64).to_bytes(8, "big")


def des_key7(k7):
    """a 7-byte key spread over 8 (parity bits left 0), as MS-CHAP does"""
    v = int.from_bytes(k7, "big")
    return bytes(((v >> (49 - 7 * i)) & 0x7f) << 1 for i in range(8))


# -------------------------------------------------------------- MS-CHAPv2
def nt_hash(password):
    """NtPasswordHash: MD4 of the password in UTF-16LE"""
    return md4(password.encode("utf-16-le"))


def challenge_hash(peer_challenge, auth_challenge, username):
    """RFC 2759's ChallengeHash: 8 bytes of SHA-1 over both challenges and
    the user name (any domain left off it)"""
    user = username.split("\\")[-1].encode()
    return hashlib.sha1(peer_challenge + auth_challenge + user).digest()[:8]


def challenge_response(challenge8, pw_hash):
    """RFC 2759's ChallengeResponse: the challenge DES'd under the hash's
    three 7-byte thirds (the last padded with zeros): 24 bytes"""
    z = pw_hash + bytes(5)
    return b"".join(des_encrypt(des_key7(z[7 * i:7 * i + 7]), challenge8)
                    for i in range(3))


def nt_response(auth_challenge, peer_challenge, username, password):
    """MS-CHAPv2's NT-Response (24 bytes)"""
    return challenge_response(challenge_hash(peer_challenge, auth_challenge,
                                             username), nt_hash(password))


_MAGIC1 = b"Magic server to client signing constant"      # (RFC 2759)
_MAGIC2 = b"Pad to make it do more than one iteration"


def authenticator_response(password, nt_resp, peer_challenge, auth_challenge,
                           username):
    """RFC 2759's AuthenticatorResponse, "S=" and 40 hex digits"""
    hh = md4(nt_hash(password))
    d = hashlib.sha1(hh + nt_resp + _MAGIC1).digest()
    d = hashlib.sha1(d + challenge_hash(peer_challenge, auth_challenge,
                                        username) + _MAGIC2).digest()
    return "S=" + d.hex().upper()


# RFC 3079's master key and its two start keys
_KM1 = b"This is the MPPE Master Key"
_SHS_PAD1 = bytes(40)
_SHS_PAD2 = b"\xf2" * 40
_KM2 = (b"On the client side, this is the send key; "
        b"on the server side, it is the receive key.")
_KM3 = (b"On the client side, this is the receive key; "
        b"on the server side, it is the send key.")


def mschapv2_msk(password, nt_resp):
    """the MSK of an EAP-MSCHAPv2 exchange (RFC 3079's master keys, as
    hostapd and wpa_supplicant make it): the server's receive key, then its
    send key (32 bytes), which the peer makes the same"""
    master = hashlib.sha1(md4(nt_hash(password)) + nt_resp +
                          _KM1).digest()[:16]

    def start_key(magic):
        return hashlib.sha1(master + _SHS_PAD1 + magic +
                            _SHS_PAD2).digest()[:16]
    # (the server's receive key is the client's send key: magic 2 on the
    # client's side)
    return start_key(_KM2) + start_key(_KM3)


# --------------------------------------------------------------- 802.11
def prf(key, label, data, nbytes):
    """IEEE 802.11's PRF (HMAC-SHA1) over @label and @data"""
    out, i = b"", 0
    while len(out) < nbytes:
        out += hmac.new(key, label + b"\x00" + data + bytes([i]),
                        hashlib.sha1).digest()
        i += 1
    return out[:nbytes]


def ptk(pmk, aa, spa, anonce, snonce, nbytes=48):
    """the pairwise transient key (KCK, KEK, TK for CCMP: 48 bytes)"""
    return prf(pmk, b"Pairwise key expansion",
               min(aa, spa) + max(aa, spa) + min(anonce, snonce) +
               max(anonce, snonce), nbytes)


def eapol_mic(kck, frame):
    """an EAPOL-Key frame's MIC (descriptor version 2: HMAC-SHA1, 16 bytes),
    over the frame with its MIC field zeroed"""
    return hmac.new(kck, frame, hashlib.sha1).digest()[:16]


def psk_pmk(passphrase, ssid):
    """WPA2-PSK's PMK: PBKDF2-SHA1 over the passphrase and SSID, 4096 times"""
    return hashlib.pbkdf2_hmac("sha1", passphrase.encode(), ssid, 4096, 32)


# ------------------------------------------------------------------ checks
def _check():
    """each piece against published vectors"""
    def eq(name, got, want):
        ok = got == want
        print(f"  {'ok  ' if ok else 'FAIL'}  {name}")
        return ok

    good = True
    h = bytes.fromhex
    # FIPS-197 appendix C.1/C.3
    k128 = h("000102030405060708090a0b0c0d0e0f")
    pt = h("00112233445566778899aabbccddeeff")
    ct = h("69c4e0d86a7b0430d8cdb78070b4c55a")
    good &= eq("AES-128 encrypt (FIPS-197 C.1)", AES(k128).encrypt(pt), ct)
    good &= eq("AES-128 decrypt (FIPS-197 C.1)", AES(k128).decrypt(ct), pt)
    k256 = h("000102030405060708090a0b0c0d0e0f"
             "101112131415161718191a1b1c1d1e1f")
    good &= eq("AES-256 encrypt (FIPS-197 C.3)", AES(k256).encrypt(pt),
               h("8ea2b7ca516745bfeafc49904b496089"))
    # RFC 3394 4.1: 128-bit key data, 128-bit KEK
    kek = h("000102030405060708090A0B0C0D0E0F")
    kd = h("00112233445566778899AABBCCDDEEFF")
    wr = h("1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5")
    good &= eq("AES key wrap (RFC 3394 4.1)", aes_wrap(kek, kd), wr)
    good &= eq("AES key unwrap (RFC 3394 4.1)", aes_unwrap(kek, wr), kd)
    # RFC 3610 packet vector #1 (8-byte MIC, 13-byte nonce)
    ck = h("C0C1C2C3C4C5C6C7C8C9CACBCCCDCECF")
    nonce = h("00000003020100A0A1A2A3A4A5")
    aad = h("0001020304050607")
    msg = h("08090A0B0C0D0E0F101112131415161718191A1B1C1D1E")
    enc = h("588C979A61C663D2F066D0C2C0F989806D5F6B61DAC384"
            "17E8D12CFDF926E0")
    good &= eq("AES-CCM encrypt (RFC 3610 #1)", ccm(ck, nonce, aad, msg), enc)
    good &= eq("AES-CCM decrypt (RFC 3610 #1)",
               ccm(ck, nonce, aad, enc, encrypt=False), msg)
    # RFC 1320 A.5
    good &= eq("MD4 \"abc\" (RFC 1320)", md4(b"abc"),
               h("a448017aaf21d8525fc10ae87aa6729d"))
    good &= eq("MD4 \"message digest\" (RFC 1320)", md4(b"message digest"),
               h("d9130a8164549fe818874806e1c7014b"))
    # DES: the classic worked example
    good &= eq("DES (133457799BBCDFF1, 0123456789ABCDEF)",
               des_encrypt(h("133457799BBCDFF1"), h("0123456789ABCDEF")),
               h("85E813540F0AB405"))
    # RFC 2759 section 9.2
    ac = h("5B5D7C7D7B3F2F3E3C2C602132262628")
    pc = h("21402324255E262A28295F2B3A337C7E")
    good &= eq("MS-CHAPv2 ChallengeHash (RFC 2759 9.2)",
               challenge_hash(pc, ac, "User"), h("D02E4386BCE91226"))
    good &= eq("MS-CHAPv2 NtPasswordHash (RFC 2759 9.2)",
               nt_hash("clientPass"), h("44EBBA8D5312B8D611474411F56989AE"))
    ntr = nt_response(ac, pc, "User", "clientPass")
    good &= eq("MS-CHAPv2 NT-Response (RFC 2759 9.2)", ntr,
               h("82309ECD8D708B5EA08FAA3981CD83544233114A3D85D6DF"))
    good &= eq("MS-CHAPv2 AuthenticatorResponse (RFC 2759 9.2)",
               authenticator_response("clientPass", ntr, pc, ac, "User"),
               "S=407A5589115FD0D6209F510FE9C04566932CDA56")
    # RFC 3079 3.5.3: the master key's first step (from the same exchange)
    master = hashlib.sha1(md4(nt_hash("clientPass")) + ntr + _KM1).digest()
    good &= eq("MPPE master key (RFC 3079 3.5.3)", master[:16],
               h("FDECE3717A8C838CB388E527AE3CDD31"))
    # (its sample is the server's: its send key, the MSK's second half)
    good &= eq("MPPE server send start key (RFC 3079 3.5.3)",
               mschapv2_msk("clientPass", ntr)[16:],
               h("8B7CDC149B993A1BA118CB153F56DCCB"))
    # IEEE 802.11i's PRF test case 1 (key 0x0b x 20, "prefix", "Hi There")
    good &= eq("802.11 PRF-192 (802.11i test case 1)",
               prf(b"\x0b" * 20, b"prefix", b"Hi There", 24),
               h("bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606"))
    # IEEE 802.11 annex J: PBKDF2 for WPA's PSK
    good &= eq("WPA2 PSK (802.11 J.4: password, IEEE)",
               psk_pmk("password", b"IEEE"),
               h("f42c6fc52df0ebef9ebb4b90b38a5f90"
                 "2e83fe1b135a70e23aed762e9710a12e"))
    print("PASS" if good else "FAIL")
    return good


if __name__ == "__main__":
    raise SystemExit(0 if _check() else 1)
