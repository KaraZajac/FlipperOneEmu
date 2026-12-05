#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""802.1X on the shared Wi-Fi air: what its own participants need to
authenticate as WPA2-Enterprise does. The TLS tunnel PEAP and EAP-TTLS run
in (TLS 1.2 through Python's ssl on memory BIOs, its keying material from
the master secret ssl writes to its key log), the medium's test certificates
(a CA and its server's, made with the openssl command once), and their MSK.

    python3 scripts/air_eap.py      checks a tunnel's two ends agree

Standard library only (and the openssl command for the certificates).
"""
import hashlib
import hmac
import os
import pathlib
import ssl
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
CERTS = ROOT / "build" / "air-certs"        # the medium's test CA and server
CIPHERS = "ECDHE-RSA-AES128-GCM-SHA256"     # (a SHA-256 PRF, TLS 1.2)


def certs():
    """the medium's test CA and its server certificate (CN
    radius.air.flipperoneemu.test), made the first time: their paths"""
    ca, crt, key = CERTS / "ca.pem", CERTS / "server.pem", CERTS / "server.key"
    if not (ca.exists() and crt.exists() and key.exists()):
        CERTS.mkdir(parents=True, exist_ok=True)
        cakey = CERTS / "ca.key"
        run = lambda *a: subprocess.run(["openssl", *a], check=True,
                                        capture_output=True)
        run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3650",
            "-keyout", str(cakey), "-out", str(ca),
            "-subj", "/O=FlipperOneEmu/CN=FlipperOneEmu air test CA")
        csr = CERTS / "server.csr"
        run("req", "-newkey", "rsa:2048", "-nodes", "-keyout", str(key),
            "-out", str(csr),
            "-subj", "/O=FlipperOneEmu/CN=radius.air.flipperoneemu.test")
        run("x509", "-req", "-in", str(csr), "-CA", str(ca), "-CAkey",
            str(cakey), "-CAcreateserial", "-days", "3650", "-out", str(crt))
    return ca, crt, key


def twin_cert():
    """an evil twin's server certificate, of a CA of its own (as an attacker
    makes one): its paths"""
    crt, key = CERTS / "twin.pem", CERTS / "twin.key"
    if not (crt.exists() and key.exists()):
        certs()
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048",
                        "-nodes", "-days", "3650", "-keyout", str(key),
                        "-out", str(crt), "-subj",
                        "/O=FlipperOneEmu/CN=radius.air.flipperoneemu.test"],
                       check=True, capture_output=True)
    return crt, key


def tls12_prf(secret, label, seed, n):
    """TLS 1.2's PRF, P_SHA256 (the cipher suites here have it)"""
    out, a = b"", label + seed
    while len(out) < n:
        a = hmac.new(secret, a, hashlib.sha256).digest()
        out += hmac.new(secret, a + label + seed, hashlib.sha256).digest()
    return out[:n]


def _hello_random(records, kind):
    """the random of the ClientHello (@kind 1) or ServerHello (2) in a
    stream of TLS records"""
    i = 0
    while i + 5 <= len(records):
        rtype, ln = records[i], int.from_bytes(records[i + 3:i + 5], "big")
        body = records[i + 5:i + 5 + ln]
        if rtype == 22 and len(body) >= 38 and body[0] == kind:
            return body[6:38]
        i += 5 + ln
    return None


class Tunnel:
    """one end of a TLS 1.2 tunnel over memory BIOs: what it has to send
    (out()), what came (feed()); once up, the inner data both ways, and
    keying material from its master secret (msk())"""

    def __init__(self, server, validate=None, name=None, cert=None):
        self.server = server
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER if server
                             else ssl.PROTOCOL_TLS_CLIENT)
        ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers(CIPHERS)
        ca, crt, key = certs()
        if server:                          # (another's: an evil twin's)
            ctx.load_cert_chain(*(cert or (crt, key)))
        else:
            ctx.check_hostname = False
            if validate:                    # the CA it trusts (a path)
                ctx.load_verify_locations(validate)
                ctx.verify_mode = ssl.CERT_REQUIRED
            else:                           # a client that checks nothing
                ctx.verify_mode = ssl.CERT_NONE
        fd, self.keylog = tempfile.mkstemp(prefix="air-tls-", suffix=".log")
        os.close(fd)
        ctx.keylog_filename = self.keylog
        self.inc, self.outg = ssl.MemoryBIO(), ssl.MemoryBIO()
        self.tls = ctx.wrap_bio(self.inc, self.outg, server_side=server,
                                server_hostname=None if server else name)
        self.seen_in, self.seen_out = b"", b""
        self.up = False
        self.error = None

    def feed(self, data):
        """TLS records from the other end"""
        if len(self.seen_in) < 16384:
            self.seen_in += data
        self.inc.write(data)
        self._step()

    def start(self):
        self._step()

    def _step(self):
        if self.up or self.error:
            return
        try:
            self.tls.do_handshake()
            self.up = True
        except ssl.SSLWantReadError:
            pass
        except ssl.SSLError as e:           # (a certificate refused ...)
            self.error = e

    def out(self):
        """TLS records to send"""
        b = self.outg.read()
        if b and len(self.seen_out) < 16384:
            self.seen_out += b
        return b

    def send(self, data):
        self.tls.write(data)

    def recv(self):
        try:
            return self.tls.read(65536)
        except (ssl.SSLWantReadError, ssl.SSLZeroReturnError):
            return b""

    def msk(self, label=b"client EAP encryption"):
        """64 bytes of keying material (PEAP's label; EAP-TTLS's is "ttls
        keying material"), from the master secret ssl logged"""
        hello_c, hello_s = ((self.seen_in, self.seen_out) if self.server
                            else (self.seen_out, self.seen_in))
        cr, sr = _hello_random(hello_c, 1), _hello_random(hello_s, 2)
        if not cr or not sr:
            return None
        for line in pathlib.Path(self.keylog).read_text().splitlines():
            w = line.split()
            if len(w) == 3 and w[0] == "CLIENT_RANDOM" and \
                    bytes.fromhex(w[1]) == cr:
                return tls12_prf(bytes.fromhex(w[2]), label, cr + sr, 64)
        return None

    def close(self):
        try:
            os.unlink(self.keylog)
        except OSError:
            pass



# -------------------------------------------------------------------- EAP
REQ, RESP, SUCCESS, FAILURE = 1, 2, 3, 4
T_IDENTITY, T_NAK, T_TTLS, T_PEAP, T_MSCHAPV2, T_TLV = 1, 3, 21, 25, 26, 33
METHODS = {"peap": T_PEAP, "ttls": T_TTLS, "mschapv2": T_MSCHAPV2}
FRAG = 1000                             # TLS bytes in one EAP message at most


def eap(code, ident, kind=None, data=b""):
    """an EAP packet (a type and its data for a request or response)"""
    body = bytes([kind]) + data if kind is not None else b""
    return bytes([code, ident]) + (4 + len(body)).to_bytes(2, "big") + body


def eap_fields(b):
    """an EAP packet's code, identifier, type and data; None if it is not
    one"""
    if len(b) < 4 or int.from_bytes(b[2:4], "big") > len(b):
        return None
    n = int.from_bytes(b[2:4], "big")
    return {"code": b[0], "id": b[1], "type": b[4] if n > 4 else None,
            "data": b[5:n]}


def eapol(kind, body=b""):
    """an EAPOL frame (version 2): 0 EAP, 1 Start"""
    return bytes([2, kind]) + len(body).to_bytes(2, "big") + body


# MS-CHAPv2 in EAP (RFC 2759's packets, opcode first)
def mschap_challenge(ms_id, challenge, name=b"air"):
    v = bytes([1, ms_id]) + (5 + 16 + len(name)).to_bytes(2, "big") + \
        bytes([16]) + challenge + name
    return v


def mschap_response(ms_id, peer_challenge, nt_resp, user):
    return (bytes([2, ms_id]) + (5 + 49 + len(user)).to_bytes(2, "big") +
            bytes([49]) + peer_challenge + bytes(8) + nt_resp + b"\x00" +
            user)


# EAP-TTLS's AVPs (RFC 5281: Diameter's), User-Name and User-Password
def avp(code, data):
    n = 8 + len(data)
    return (code.to_bytes(4, "big") + bytes([0x40]) + n.to_bytes(3, "big") +
            data + bytes(-n % 4))


def avps(b):
    out, i = {}, 0
    while i + 8 <= len(b):
        code = int.from_bytes(b[i:i + 4], "big")
        n = int.from_bytes(b[i + 5:i + 8], "big")
        hl = 12 if b[i + 4] & 0x80 else 8
        out[code] = b[i + hl:i + n]
        i += n + (-n % 4)
    return out


class _Tls:
    """an EAP-TLS-framed tunnel's messages (PEAP's and TTLS's): flags (L
    length included, M more to come, S start), fragmented at FRAG, each
    fragment acknowledged with an empty message"""

    def __init__(self, tunnel, version=0):
        self.t, self.v = tunnel, version
        self.pending = b""                  # to send, beyond a fragment
        self.inbuf = b""                    # a message coming in pieces

    def take(self, data):
        """an incoming message's TLS bytes: True once whole (fed to the
        tunnel), False for a fragment to acknowledge"""
        if not data:
            return True                     # (an acknowledgement)
        flags, rest = data[0], data[1:]
        if flags & 0x80:
            rest = rest[4:]
        self.inbuf += rest
        if flags & 0x40:
            return False
        b, self.inbuf = self.inbuf, b""
        if b:
            self.t.feed(b)
        return True

    def give(self, start=False):
        """the next message's data: what the tunnel has to send, its first
        fragment (the rest kept for the acknowledgements)"""
        self.pending += self.t.out()
        b, self.pending = self.pending[:FRAG], self.pending[FRAG:]
        flags = self.v | (0x20 if start else 0)
        if self.pending or (b and len(b) == FRAG):
            if self.pending:
                flags |= 0x40
        if b and (self.pending or len(b) == FRAG):
            total = len(b) + len(self.pending)
            return bytes([flags | 0x80]) + total.to_bytes(4, "big") + b
        return bytes([flags]) + b

    def more(self):
        return bool(self.pending)


class Supplicant:
    """a client's side of 802.1X: its method (peap, ttls or mschapv2), its
    identity and password, the identity it gives outside a tunnel
    (anonymous), and the CA it checks a tunnel's server against (a path; None
    for a client that checks nothing). answer() takes an EAP packet from the
    authenticator and returns its own; msk once it has succeeded"""

    def __init__(self, method, identity, password, outer=None, validate=None):
        self.method, self.identity, self.password = method, identity, password
        self.outer = outer or identity
        self.validate = validate
        self.tls = self.tunnel = None
        self.msk = None
        self.done = None                    # True succeeded, False failed
        self.inner_state = None
        self.auth_challenge = self.peer_challenge = self.nt_resp = None

    def answer(self, pkt):
        f = eap_fields(pkt)
        if not f:
            return None
        if f["code"] == SUCCESS:
            self.done = self.msk is not None
            return None
        if f["code"] == FAILURE:
            self.done = False
            return None
        if f["code"] != REQ:
            return None
        if f["type"] == T_IDENTITY:
            who = self.outer if self.method in ("peap", "ttls") else \
                self.identity
            return eap(RESP, f["id"], T_IDENTITY, who.encode())
        want = METHODS[self.method]
        if f["type"] != want:               # another method: a NAK, ours
            return eap(RESP, f["id"], T_NAK, bytes([want]))
        if want == T_MSCHAPV2:
            out = self._mschap(f["data"], f["id"])
            return eap(RESP, f["id"], T_MSCHAPV2, out) if out is not None \
                else None
        return self._tunnelled(f)

    def _mschap(self, d, ident):
        """MS-CHAPv2's peer: its response to a challenge, its success
        response (the authenticator's proof checked: the MSK then)"""
        if not d:
            return None
        op = d[0]
        if op == 1 and len(d) >= 21:        # challenge
            self.auth_challenge = d[5:21]
            self.peer_challenge = os.urandom(16)
            import air_crypto as ac
            self.nt_resp = ac.nt_response(self.auth_challenge,
                                          self.peer_challenge,
                                          self.identity, self.password)
            return mschap_response(d[1], self.peer_challenge, self.nt_resp,
                                   self.identity.encode())
        if op == 3 and self.nt_resp:        # success: its "S=" checked
            import air_crypto as ac
            want = ac.authenticator_response(self.password, self.nt_resp,
                                             self.peer_challenge,
                                             self.auth_challenge,
                                             self.identity)
            if d[4:4 + 42].decode("ascii", "replace") != want:
                self.done = False
                return None
            if self.method == "mschapv2":
                self.msk = ac.mschapv2_msk(self.password, self.nt_resp)
            return bytes([3])
        if op == 4:                         # failure
            self.done = False
            return bytes([4])
        return None

    def _tunnelled(self, f):
        """PEAP's or EAP-TTLS's outer half: the TLS handshake, then the
        inner exchange through the tunnel"""
        d, kind = f["data"], f["type"]
        if self.tls is None:
            if not d or not d[0] & 0x20:    # (a start first)
                return None
            self.tunnel = Tunnel(False, self.validate)
            self.tls = _Tls(self.tunnel)
            self.tunnel.start()
            return eap(RESP, f["id"], kind, self.tls.give())
        if not self.tls.take(d):            # a fragment: acknowledged
            return eap(RESP, f["id"], kind, bytes([0]))
        if self.tls.more() and len(d) <= 1:  # our fragments, one by one
            return eap(RESP, f["id"], kind, self.tls.give())
        if self.tunnel.error:               # (a server it does not trust)
            self.done = False
            return None
        if not self.tunnel.up:
            return eap(RESP, f["id"], kind, self.tls.give())
        inner = self.tunnel.recv()
        if kind == T_TTLS:
            if self.inner_state is None:    # its credentials, once
                self.inner_state = "sent"
                self.tunnel.send(avp(1, self.identity.encode()) +
                                 avp(2, self.password.encode() +
                                     bytes(-len(self.password) % 16 or 0)))
                self.msk = self.tunnel.msk(b"ttls keying material")
            return eap(RESP, f["id"], kind, self.tls.give())
        if inner:                           # PEAPv0's inner exchange
            out = self._peap_inner(inner)
            if out is not None:
                self.tunnel.send(out)
        return eap(RESP, f["id"], kind, self.tls.give())

    def _peap_inner(self, inner):
        """PEAPv0's inner EAP: its header left off (but for an EAP-TLV
        packet's): an identity, MS-CHAPv2, then the result"""
        if len(inner) >= 5 and inner[0] == REQ and inner[4] == T_TLV:
            ok = inner[5:11] == b"\x80\x03\x00\x02\x00\x01"   # Result: success
            if ok:
                self.msk = self.tunnel.msk()
            return eap(RESP, inner[1], T_TLV,
                       b"\x80\x03\x00\x02\x00" + (b"\x01" if ok else b"\x02"))
        if inner[0] == T_IDENTITY:
            return bytes([T_IDENTITY]) + self.identity.encode()
        if inner[0] == T_MSCHAPV2:
            out = self._mschap(inner[1:], 0)
            return bytes([T_MSCHAPV2]) + out if out is not None else None
        return bytes([T_NAK, T_MSCHAPV2])


class Server:
    """an authenticator's EAP server: its users (identity -> password),
    the method it offers first (a client's NAK naming another of PEAP,
    EAP-TTLS or EAP-MSCHAPv2 is taken). start() gives the first request;
    answer() takes a client's response and returns the next request, or the
    end: a Success (msk set) or a Failure. A capture of each MS-CHAPv2
    response it got (its user, both challenges, its NT-Response) is kept,
    as an evil twin's would be"""

    def __init__(self, users, offer="peap", cert=None):
        self.users, self.offer, self.cert = users, offer, cert
        self.id = random_id()
        self.method = None
        self.identity = None
        self.tls = self.tunnel = None
        self.msk = None
        self.captured = []
        self.challenge = None
        self.inner = None

    def _next(self, kind=None, data=b"", code=REQ):
        self.id = (self.id + 1) & 0xff
        return eap(code, self.id, kind, data)

    def start(self):
        return self._next(T_IDENTITY)

    def answer(self, pkt):
        f = eap_fields(pkt)
        if not f or f["code"] != RESP:
            return None
        if f["type"] == T_IDENTITY and self.method is None:
            self.identity = f["data"].decode("utf-8", "replace")
            return self._begin(METHODS[self.offer])
        if f["type"] == T_NAK and f["data"] and \
                f["data"][0] in METHODS.values():
            return self._begin(f["data"][0])
        if f["type"] == T_MSCHAPV2 and self.method == T_MSCHAPV2:
            return self._mschap(f["data"], self.identity, outer=True)
        if f["type"] in (T_PEAP, T_TTLS) and self.method == f["type"]:
            return self._tunnelled(f)
        return self._next(code=FAILURE)

    def _begin(self, method):
        self.method = method
        if method == T_MSCHAPV2:
            self.challenge = os.urandom(16)
            return self._next(T_MSCHAPV2, mschap_challenge(self.id + 1 & 0xff,
                                                           self.challenge))
        self.tunnel = Tunnel(True, cert=self.cert)
        self.tls = _Tls(self.tunnel)
        return self._next(method, bytes([0x20]))        # start

    def _mschap(self, d, identity, outer):
        """MS-CHAPv2's authenticator: the peer's response checked (its
        user's password), the proof, then its success response"""
        import air_crypto as ac
        if d and d[0] == 2 and len(d) >= 54:            # response
            peer_c, nt = d[5:21], d[29:53]
            user = d[54:].decode("utf-8", "replace")
            self.captured.append({"user": user, "auth_challenge":
                                  self.challenge, "peer_challenge": peer_c,
                                  "nt_response": nt})
            pw = self.users.get(user)
            if pw is None or ac.nt_response(self.challenge, peer_c, user,
                                            pw) != nt:
                fail = bytes([4, d[1]]) + b"\x00\x0eE=691 R=0 V=3"
                return self._wrap(T_MSCHAPV2, fail, outer)
            self.inner = (pw, nt)
            proof = ac.authenticator_response(pw, nt, peer_c, self.challenge,
                                              user).encode()
            ok = bytes([3, d[1]]) + (4 + len(proof)).to_bytes(2, "big") + \
                proof
            return self._wrap(T_MSCHAPV2, ok, outer)
        if d and d[0] == 3 and self.inner:              # its success
            if outer:
                self.msk = ac.mschapv2_msk(*self.inner)
                return self._next(code=SUCCESS)
            return self._tlv(True)
        return self._next(code=FAILURE) if outer else self._tlv(False)

    def _wrap(self, kind, data, outer):
        if outer:
            return self._next(kind, data)
        self.tunnel.send(bytes([kind]) + data)          # (PEAPv0: no header)
        return self._next(T_PEAP, self.tls.give())

    def _tlv(self, ok):
        self.tunnel.send(eap(REQ, (self.id + 1) & 0xff, T_TLV,
                             b"\x80\x03\x00\x02\x00" +
                             (b"\x01" if ok else b"\x02")))
        self.inner = ("tlv", ok)
        return self._next(T_PEAP, self.tls.give())

    def _tunnelled(self, f):
        if not self.tls.take(f["data"]):
            return self._next(self.method, bytes([0]))  # (acknowledged)
        if self.tls.more() and len(f["data"]) <= 1:
            return self._next(self.method, self.tls.give())
        if self.tunnel.error:
            return self._next(code=FAILURE)
        if not self.tunnel.up:
            return self._next(self.method, self.tls.give())
        inner = self.tunnel.recv()
        if self.method == T_TTLS:
            a = avps(inner) if inner else {}
            if 1 in a and 2 in a:           # PAP: its password checked
                user = a[1].decode("utf-8", "replace")
                pw = a[2].rstrip(b"\x00").decode("utf-8", "replace")
                self.captured.append({"user": user, "password": pw})
                if self.users.get(user) == pw:
                    self.msk = self.tunnel.msk(b"ttls keying material")
                    return self._next(code=SUCCESS)
                return self._next(code=FAILURE)
            return self._next(self.method, self.tls.give())
        # PEAPv0
        if self.inner == ("tlv", True) and inner[:1] == bytes([RESP]):
            self.msk = self.tunnel.msk()
            return self._next(code=SUCCESS)
        if self.inner and self.inner[0] == "tlv":
            return self._next(code=FAILURE)
        if not inner:                       # the tunnel up: inner identity
            self.tunnel.send(bytes([T_IDENTITY]))
            return self._next(T_PEAP, self.tls.give())
        if inner[0] == T_IDENTITY:
            self.identity = inner[1:].decode("utf-8", "replace")
            self.challenge = os.urandom(16)
            return self._wrap(T_MSCHAPV2, mschap_challenge(
                (self.id + 1) & 0xff, self.challenge), False)
        if inner[0] == T_MSCHAPV2:
            return self._mschap(inner[1:], self.identity, outer=False)
        return self._tlv(False)


def random_id():
    return os.urandom(1)[0]

def _check():
    ok = True

    def check(what, cond):
        nonlocal ok
        ok &= bool(cond)
        print(f"  {'ok  ' if cond else 'FAIL'}  {what}")
    ca, _, _ = certs()

    def tunnel(validate):
        c, s = Tunnel(False, validate), Tunnel(True)
        c.start()
        for _ in range(10):
            b = c.out()
            if b:
                s.feed(b)
            b = s.out()
            if b:
                c.feed(b)
            if (c.up and s.up) or c.error or s.error:
                break
        return c, s
    c, s = tunnel(str(ca))
    check("a tunnel: a client that checks the server against its CA, up",
          c.up and s.up)
    c.send(b"inner")
    s.feed(c.out())
    check("... data through it", s.recv() == b"inner")
    check("... both ends' MSK the same (PEAP's label), 64 bytes",
          c.msk() and c.msk() == s.msk() and len(c.msk()) == 64)
    check("... and EAP-TTLS's another",
          c.msk(b"ttls keying material") == s.msk(b"ttls keying material")
          and c.msk(b"ttls keying material") != c.msk())
    other = CERTS / "other-ca.pem"
    if not other.exists():
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048",
                        "-nodes", "-days", "3650", "-keyout", os.devnull,
                        "-out", str(other), "-subj", "/CN=another CA"],
                       check=True, capture_output=True)
    c2, s2 = tunnel(str(other))
    check("a client that trusts another CA refuses the server",
          c2.error is not None and not c2.up)
    c3, s3 = tunnel(None)
    check("a client that checks nothing takes any server", c3.up and s3.up)
    for t in (c, s, c2, s2, c3, s3):
        t.close()

    def run(sup, srv):
        """an exchange to its end: who got what"""
        pkt = srv.start()
        for _ in range(60):
            out = sup.answer(pkt)
            f = eap_fields(pkt)
            if f["code"] in (SUCCESS, FAILURE) or out is None:
                break
            pkt = srv.answer(out)
            if pkt is None:
                break
        return sup, srv
    users = {"alice@corp.test": "alice-secret", "bob@corp.test": "bob-pass"}
    for method, val in (("mschapv2", None), ("peap", str(ca)),
                        ("peap", None), ("ttls", str(ca))):
        sup, srv = run(Supplicant(method, "alice@corp.test", "alice-secret",
                                  "anonymous@corp.test", val),
                       Server(users))
        check(f"{method} ({'its server checked' if val else 'unchecked'}): "
              "the client's password taken, both ends' MSK the same",
              sup.done and srv.msk and sup.msk == srv.msk)
    sup, srv = run(Supplicant("peap", "bob@corp.test", "wrong",
                              "anonymous@corp.test", str(ca)), Server(users))
    check("peap with a wrong password: refused (MS-CHAPv2's E=691, the "
          "result a failure)", not sup.done and not srv.msk)
    # an evil twin: the same network's name, a certificate of its own CA, no
    # users (it knows no password: it captures)
    twin = twin_cert()
    sup, srv = run(Supplicant("peap", "alice@corp.test", "alice-secret",
                              "anonymous@corp.test", str(ca)),
                   Server({}, cert=twin))
    check("a client that checks the server refuses an evil twin's "
          "certificate: nothing of its credentials sent",
          not sup.done and not srv.captured)
    sup, srv = run(Supplicant("peap", "alice@corp.test", "alice-secret",
                              "anonymous@corp.test", None),
                   Server({}, cert=twin))
    cap = srv.captured[0] if srv.captured else None
    import air_crypto as ac
    cracked = cap and ac.nt_response(cap["auth_challenge"],
                                     cap["peer_challenge"], cap["user"],
                                     "alice-secret") == cap["nt_response"]
    check("one that checks nothing gives the twin its MS-CHAPv2 response "
          "(its user, both challenges, its NT-Response): the password found "
          "from it offline", cap and cap["user"] == "alice@corp.test" and
          cracked)
    sup, srv = run(Supplicant("ttls", "alice@corp.test", "alice-secret",
                              "anonymous@corp.test", None),
                   Server({}, offer="ttls", cert=twin))
    check("... over EAP-TTLS/PAP, its password itself",
          srv.captured and srv.captured[0].get("password") == "alice-secret")
    print("PASS" if ok else "FAIL")
    return ok


if __name__ == "__main__":
    raise SystemExit(0 if _check() else 1)
