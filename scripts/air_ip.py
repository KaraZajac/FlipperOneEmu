#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""IPv4 on the shared Wi-Fi air (scripts/wifi_air.py): its client devices'
own, and the network behind its access point. Driven by Ethernet frames
(destination, source, ethertype, payload) and the time, no sockets.

  Host    a client device's IPv4, and what a phone, laptop or tablet does
          with it on joining a network: DHCP for an address (its router, its
          DNS server, a captive portal's API, RFC 8910), ARP, DNS, TCP (a
          connection at a time), HTTP/1.0; then its operating system's
          captive-portal check (Android's generate_204, Windows'
          connecttest.txt, Apple's hotspot-detect), and behind a portal its
          sign-in page's form filled in and submitted, then the check again;
          then a DNS lookup now and then, as its OS makes in the background.
  Net     the network behind an access point, as its clients find it: one
          host that is their router, DHCP server, DNS server and web server,
          the internet behind it or a captive portal in front of it.
  Portal  what that web server answers: as the internet answers each
          check, or (captive) a redirect to its sign-in page until a client
          signs in, keeping what each gave. scripts/wifi_portal.py serves the
          same from a device's own sockets.

    python3 scripts/air_ip.py       its self-test: checksums, then each kind
                                    of client against each kind of network

Standard library only.
"""
import html
import json
import random
import re
import struct
import urllib.parse
import zlib

BCAST = b"\xff" * 6
ZERO, ALL = b"\x00" * 4, b"\xff" * 4
ETH_IP, ETH_ARP = 0x0800, 0x0806
FIN, SYN, RST, PSH, ACK = 1, 2, 4, 8, 16
M32 = 0xffffffff
MAGIC = b"\x63\x82\x53\x63"             # DHCP's magic cookie
MSS = struct.pack("!BBH", 2, 4, 1460)   # TCP's MSS option, in a SYN

# each operating system's captive-portal check: the URL it fetches, the
# status the internet answers with, and a text the answer has
CHECKS = {
    "android": ("http://connectivitycheck.gstatic.com/generate_204", 204,
                None),
    "windows": ("http://www.msftconnecttest.com/connecttest.txt", 200,
                b"Microsoft Connect Test"),
    "apple": ("http://captive.apple.com/hotspot-detect.html", 200,
              b"Success"),
}
# the names each OS looks up in the background, now and then (its clock,
# its push service, its store, its home page), as real ones never stop doing
LOOKUPS = {
    "android": ("time.android.com", "mtalk.google.com", "play.googleapis.com",
                "www.google.com"),
    "windows": ("time.windows.com", "login.live.com",
                "settings-win.data.microsoft.com", "www.bing.com"),
    "apple": ("time.apple.com", "gateway.icloud.com", "api.push.apple.com",
              "www.apple.com"),
}
AGENTS = {"android": "Dalvik/2.1.0 (Linux; U; Android 15)",
          "windows": "Microsoft NCSI",
          "apple": "CaptiveNetworkSupport-481.40.2 wispr"}


# ------------------------------------------------------------- the codecs
def csum(b):
    """the Internet checksum (RFC 1071)"""
    if len(b) % 2:
        b += b"\x00"
    s = sum(struct.unpack(f"!{len(b) // 2}H", b))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff


def ip_packet(src, dst, proto, payload, ident=0):
    """an IPv4 datagram: no options, don't-fragment, TTL 64"""
    h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), ident,
                    0x4000, 64, proto, 0, src, dst)
    return h[:10] + struct.pack("!H", csum(h)) + h[12:] + payload


def udp(src, dst, sport, dport, data):
    u = struct.pack("!HHHH", sport, dport, 8 + len(data), 0) + data
    c = csum(src + dst + struct.pack("!BBH", 0, 17, len(u)) + u)
    return u[:6] + struct.pack("!H", c or 0xffff) + u[8:]


def tcp(src, dst, sport, dport, seq, ack, flags, data=b"", opts=b""):
    t = struct.pack("!HHIIBBHHH", sport, dport, seq & M32, ack & M32,
                    (20 + len(opts)) // 4 << 4, flags, 65535, 0, 0)
    t += opts + data
    c = csum(src + dst + struct.pack("!BBH", 0, 6, len(t)) + t)
    return t[:16] + struct.pack("!H", c) + t[18:]


def arp(op, sha, spa, tha, tpa):
    return struct.pack("!HHBBH6s4s6s4s", 1, ETH_IP, 6, 4, op, sha, spa, tha,
                       tpa)


def dotted(ip):
    return ".".join(str(b) for b in ip) if ip else "-"


def parse_ip(s):
    try:
        parts = [int(x) for x in s.split(".")]
    except ValueError:
        return None
    if len(parts) != 4 or not all(0 <= x < 256 for x in parts):
        return None
    return bytes(parts)


def mac_str(m):
    return ":".join(f"{b:02x}" for b in m)


def dhcp_opts(b):
    """a DHCP packet's options (after its magic cookie): code -> value"""
    o, i = {}, 0
    while i < len(b) and b[i] != 255:
        if b[i] == 0:
            i += 1
            continue
        o[b[i]] = b[i + 2:i + 2 + b[i + 1]]
        i += 2 + b[i + 1]
    return o


def dns_name(host):
    return b"".join(bytes([len(p)]) + p.encode() for p in
                    host.strip(".").split(".") if p) + b"\x00"


def read_name(m, i):
    """a DNS name at @i of message @m (compressed or not), and where it
    ends"""
    labels, end = [], None
    for _ in range(64):
        n = m[i]
        if n & 0xc0 == 0xc0:                    # a pointer
            end = i + 2 if end is None else end
            i = (n & 0x3f) << 8 | m[i + 1]
            continue
        if n == 0:
            return ".".join(labels).lower(), i + 1 if end is None else end
        labels.append(m[i + 1:i + 1 + n].decode("ascii", "replace"))
        i += 1 + n
    raise ValueError("a DNS name that does not end")


def fake_ip(name):
    """the address the medium's internet gives @name: in TEST-NET-3
    (RFC 5737), the same each time"""
    return bytes([203, 0, 113, 1 + zlib.crc32(name.encode()) % 254])


def attr(tag, name):
    """an HTML tag's attribute @name, unescaped, or None"""
    m = re.search(rb"(?<![\w-])" + name.encode() +
                  rb"""\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'>]+))""", tag,
                  re.I)
    if not m:
        return None
    v = next(g for g in m.groups() if g is not None)
    return html.unescape(v.decode("utf-8", "replace"))


def http_head(raw):
    """an HTTP message's first line's words, its headers (lowercase names)
    and its body"""
    head, _, body = raw.partition(b"\r\n\r\n")
    lines = head.decode("latin-1").split("\r\n")
    hdrs = {}
    for line in lines[1:]:
        k, _, v = line.partition(":")
        hdrs[k.strip().lower()] = v.strip()
    return lines[0].split(" ", 2), hdrs, body


# ------------------------------------------------------------- the client
class Host:
    """a client device's IPv4, fed the Ethernet frames it receives
    (receive) and the time (tick); out() gives what it sends: (destination
    MAC, ethertype, payload). What it does it notes; what its check found is
    found ("internet", "portal", then "through" or "behind")"""

    def __init__(self, mac, name, kind="android", login=None):
        self.mac, self.name = mac, name
        self.kind = kind if kind in CHECKS else "android"
        self.login = login or {"email": f"{name}@air.test",
                               "password": f"{name}-pass"}
        self.ip, self.mask = ZERO, None
        self.router = self.dns = self.api = None
        self.arp, self.asked = {}, {}           # IP -> MAC; IP -> when asked
        self.resolved = {}                      # name -> IP
        self.outq, self.notes = [], []
        self.xid = random.getrandbits(32)
        self.dhcp, self.tries, self.offer = "discover", 0, None
        self.said_no_dhcp = False
        self.due = self.now = 0.0
        self.ipid = random.getrandbits(16)
        self.conn = self.query = None
        self.work = []                          # what it fetches next
        self.found = None
        self.hops = 0                           # redirects followed
        self.chatter = 0.0                      # its next background lookup
        self.ports = iter(range(random.randint(40000, 50000), 65000))

    def out(self):
        q, self.outq = self.outq, []
        return q

    def note(self, what):
        self.notes.append(what)

    def next_due(self):
        return self.due

    # ---------------------------------------------------------- sending
    def _ip(self, dst, proto, payload):
        """an IP datagram to @dst (through its router if off its subnet);
        False while its next hop's MAC is still being asked for"""
        mac = BCAST if dst == ALL else self._next_hop(dst)
        if mac is None:
            return False
        self.ipid = (self.ipid + 1) & 0xffff
        self.outq.append((mac, ETH_IP, ip_packet(self.ip, dst, proto, payload,
                                                 self.ipid)))
        return True

    def _next_hop(self, ip):
        local = self.mask and all((a ^ b) & m == 0 for a, b, m in
                                  zip(ip, self.ip, self.mask))
        hop = ip if local or not self.router else self.router
        if hop in self.arp:
            return self.arp[hop]
        if self.now - self.asked.get(hop, -9.0) >= 1.0:     # (ARP, at most
            self.asked[hop] = self.now                      # once a second)
            self.outq.append((BCAST, ETH_ARP, arp(1, self.mac, self.ip,
                                                  bytes(6), hop)))
        return None

    # ---------------------------------------------------------- DHCP
    def _dhcp_send(self, kind):
        o = MAGIC + bytes([53, 1, kind])
        if kind == 3:                           # (the address offered)
            o += bytes([50, 4]) + self.offer[0]
            if self.offer[1]:
                o += bytes([54, 4]) + self.offer[1]
        o += bytes([55, 6, 1, 3, 6, 15, 51, 114])
        nm = self.name.encode()[:32]
        o += bytes([12, len(nm)]) + nm + bytes([61, 7, 1]) + self.mac + b"\xff"
        # (Windows asks for its answers broadcast; the others take them
        # unicast)
        flags = 0x8000 if self.kind == "windows" else 0
        bootp = (struct.pack("!BBBBIHH", 1, 1, 6, 0, self.xid, 0, flags) +
                 ZERO * 4 + self.mac + bytes(10 + 192) + o)
        self.outq.append((BCAST, ETH_IP, ip_packet(
            ZERO, ALL, 17, udp(ZERO, ALL, 68, 67, bootp))))

    def _dhcp_tick(self, now):
        if self.tries >= 4:                     # (no DHCP server: later)
            if not self.said_no_dhcp:
                self.note("no DHCP server answers")
                self.said_no_dhcp = True
            self.dhcp, self.tries, self.offer = "discover", 0, None
            self.due = now + 20.0
            return
        self.tries += 1
        self._dhcp_send(1 if self.dhcp == "discover" else 3)
        self.due = now + 2.0

    def _dhcp_in(self, p):
        if (len(p) < 240 or p[0] != 2 or p[236:240] != MAGIC or
                p[4:8] != struct.pack("!I", self.xid)):
            return
        o = dhcp_opts(p[240:])
        kind, yi = o.get(53, b"\x00")[:1], p[16:20]
        if kind == b"\x02" and self.dhcp == "discover":         # an offer
            self.offer = (yi, o.get(54, b"")[:4])
            self.dhcp, self.tries = "request", 1
            self._dhcp_send(3)
            self.due = self.now + 2.0
        elif kind == b"\x05" and self.dhcp == "request":        # its lease
            self.ip, self.mask = yi, o.get(1, b"\xff\xff\xff\x00")[:4]
            self.router = o.get(3, b"")[:4] or None
            self.dns = o.get(6, b"")[:4] or None
            api = o.get(114)
            self.api = api.decode("utf-8", "replace") if api else None
            self.dhcp = "bound"
            self.note(f"leased {dotted(self.ip)} (router {dotted(self.router)}"
                      f", DNS {dotted(self.dns)}" +
                      (f", its portal's API {self.api}" if self.api else "") +
                      ")")
            # a device's first steps on a network: its portal's API if DHCP
            # named one (RFC 8908), else its captive-portal check
            self.work = [self._item("GET", self.api, "api") if self.api else
                         self._item("GET", CHECKS[self.kind][0], "check")]
            self.due = self.now
            self.chatter = self.now + random.uniform(4.0, 8.0)
        elif kind == b"\x06":                                   # refused
            self.dhcp, self.tries, self.offer = "discover", 0, None

    # ---------------------------------------------------------- its steps
    def _item(self, method, url, why, body=b""):
        return {"method": method, "url": url, "why": why, "body": body,
                "until": None}

    def _drop_item(self):
        if self.work:
            self.work.pop(0)

    def tick(self, now):
        self.now = now
        if now < self.due:
            return
        if self.dhcp != "bound":
            self._dhcp_tick(now)
            return
        if self.conn:
            self._tcp_tick(now)
        elif self.work:
            self._step(now)
        elif now >= self.chatter:               # (idle: a background lookup)
            self.work.append(self._item("DNS", random.choice(
                LOOKUPS[self.kind]), "background"))
            self.chatter = now + random.uniform(6.0, 12.0)
            self._step(now)
        self.due = now + (0.25 if self.conn or self.work else
                          max(0.25, self.chatter - now))

    def _step(self, now):
        w = self.work[0]
        if w["until"] is None:
            w["until"] = now + 20.0
        elif now > w["until"]:
            self.note(f"gave up on {w['url']}")
            self._drop_item()
            return
        if w["method"] == "DNS":                # a lookup alone (uncached)
            self._resolve(w["url"], now)
            return
        u = urllib.parse.urlsplit(w["url"])
        if u.scheme != "http":
            self.note(f"not followed: {w['url']}")
            self._drop_item()
            return
        host = (u.hostname or "").lower()
        ip = parse_ip(host) or self.resolved.get(host)
        if ip is None:
            self._resolve(host, now)
            return
        path = (u.path or "/") + ("?" + u.query if u.query else "")
        req = (f"{w['method']} {path} HTTP/1.0\r\nHost: {u.netloc}\r\n"
               f"User-Agent: {AGENTS[self.kind]}\r\nAccept: " +
               ("application/captive+json" if w["why"] == "api" else "*/*") +
               "\r\n")
        if w["method"] == "POST":
            req += ("Content-Type: application/x-www-form-urlencoded\r\n"
                    f"Content-Length: {len(w['body'])}\r\n")
        req = (req + "Connection: close\r\n\r\n").encode() + w["body"]
        self._tcp_open(ip, u.port or 80, req, now)

    # ---------------------------------------------------------- DNS
    def _resolve(self, host, now):
        q = self.query
        if q is None or q["name"] != host:
            if not self.dns:
                self.note(f"no DNS server for {host}")
                self._drop_item()
                return
            q = self.query = {"name": host, "id": random.getrandbits(16),
                              "port": next(self.ports), "tries": 0,
                              "due": 0.0}
        if now < q["due"]:
            return
        if q["tries"] >= 3:
            if self.work[0]["method"] != "DNS":
                self.note(f"DNS {host}: no answer")
            self.query = None
            self._drop_item()
            return
        m = (struct.pack("!HHHHHH", q["id"], 0x0100, 1, 0, 0, 0) +
             dns_name(host) + struct.pack("!HH", 1, 1))
        if self._ip(self.dns, 17, udp(self.ip, self.dns, q["port"], 53, m)):
            q["tries"] += 1
            q["due"] = now + 2.0

    def _dns_in(self, dport, m):
        q = self.query
        if not q or dport != q["port"] or len(m) < 12:
            return
        qid, flags, qd, an = struct.unpack_from("!HHHH", m)
        if qid != q["id"] or not flags & 0x8000:
            return
        i, addr = 12, None
        for _ in range(qd):
            i = read_name(m, i)[1] + 4
        for _ in range(an):
            i = read_name(m, i)[1]
            rtype, _, _, rdlen = struct.unpack_from("!HHIH", m, i)
            i += 10
            if rtype == 1 and rdlen == 4:
                addr = m[i:i + 4]
                break
            i += rdlen
        self.query = None
        if self.work and self.work[0]["method"] == "DNS":
            self._drop_item()                   # (a background one: done)
            if addr:
                self.resolved[q["name"]] = addr
            return
        if addr:
            self.resolved[q["name"]] = addr
            self.note(f"DNS {q['name']} -> {dotted(addr)}")
            self.due = self.now
        else:
            self.note(f"DNS {q['name']}: no address")
            self._drop_item()

    # ---------------------------------------------------------- TCP
    def _tcp_open(self, ip, port, req, now):
        self.conn = {"ip": ip, "port": port, "sport": next(self.ports),
                     "iss": random.getrandbits(32), "state": "syn",
                     "req": req, "rcv": 0, "got": b"", "sent": 0, "due": 0.0,
                     "until": now + 10.0}
        self._tcp_tick(now)

    def _seg(self, flags, data=b"", seq=None):
        c = self.conn
        seq = c["iss"] + 1 + c["sent"] if seq is None else seq
        return self._ip(c["ip"], 6, tcp(self.ip, c["ip"], c["sport"],
                                        c["port"], seq, c["rcv"], flags, data,
                                        MSS if flags & SYN else b""))

    def _tcp_tick(self, now):
        c = self.conn
        if now > c["until"]:
            self.note(f"TCP to {dotted(c['ip'])}:{c['port']}: no answer")
            self.conn = None
            self._drop_item()
            return
        if now < c["due"]:
            return
        c["due"] = now + 1.0                    # (again in a second)
        if c["state"] == "syn":
            self._seg(SYN, seq=c["iss"])
        elif c["sent"] < len(c["req"]):
            self._seg(PSH | ACK, c["req"][c["sent"]:c["sent"] + 1400])

    def _tcp_in(self, src, seg):
        c = self.conn
        if not c or src != c["ip"] or len(seg) < 20:
            return
        sport, dport, seq, ack, off, flags = struct.unpack_from("!HHIIBB",
                                                                seg)
        if sport != c["port"] or dport != c["sport"]:
            return
        data = seg[(off >> 4) * 4:]
        if flags & RST:
            self.note(f"TCP to {dotted(c['ip'])}:{c['port']}: refused")
            self.conn = None
            self._drop_item()
            return
        if c["state"] == "syn":
            if flags & SYN and flags & ACK and ack == (c["iss"] + 1) & M32:
                c["rcv"] = (seq + 1) & M32
                c["state"], c["due"] = "est", self.now + 1.0
                self._seg(ACK)
                self._seg(PSH | ACK, c["req"][:1400])
            return
        if flags & ACK:
            n = (ack - c["iss"] - 1) & M32
            if c["sent"] < n <= len(c["req"]):
                c["sent"], c["due"] = n, self.now + 1.0
                if n < len(c["req"]):
                    self._seg(PSH | ACK, c["req"][n:n + 1400])
        if data and seq == c["rcv"]:            # (in order only)
            c["got"] += data
            c["rcv"] = (c["rcv"] + len(data)) & M32
            c["until"] = self.now + 10.0
        if flags & FIN and (seq + len(data)) & M32 == c["rcv"]:
            c["rcv"] = (c["rcv"] + 1) & M32     # its answer whole
            self._seg(FIN | ACK)
            self.conn = None
            self._http_done(c["got"])
            return
        if data:
            self._seg(ACK)

    # ---------------------------------------------------------- HTTP
    def _http_done(self, raw):
        if not self.work:
            return
        w = self.work.pop(0)
        first, hdrs, body = http_head(raw)
        try:
            status = int(first[1])
        except (IndexError, ValueError):
            status = 0
        loc = hdrs.get("location")
        nxt = (urllib.parse.urljoin(w["url"], loc)
               if status in (301, 302, 303, 307, 308) and loc else None)
        self.note(f"{w['method']} {w['url']} -> {status}" +
                  (f" {nxt}" if nxt else ""))
        why, check = w["why"], CHECKS[self.kind]
        self.due = self.now
        if why in ("check", "recheck"):
            if status == check[1] and (check[2] is None or check[2] in body):
                self.found = "internet" if why == "check" else "through"
                self.note("no captive portal: the internet" if why == "check"
                          else "through the portal: the internet")
            elif why == "recheck":
                self.found = "behind"
                self.note("still behind the portal")
            else:
                self.found = "portal"
                self.note("behind a captive portal")
                self._portal(w["url"], nxt, body)
        elif why == "api":
            try:
                j = json.loads(body)
            except ValueError:
                j = None
            if isinstance(j, dict) and "captive" in j:
                url = j.get("user-portal-url")
                if j["captive"] and url:
                    self.found = "portal"
                    self.note(f"its portal's API: captive, sign in at {url}")
                    self.work.insert(0, self._item("GET", url, "portal"))
                else:
                    self.note("its portal's API: not captive")
                    self.work.insert(0, self._item("GET", check[0], "check"))
            else:                               # (not an API: a page)
                self._portal(w["url"], nxt, body)
        elif why == "portal":
            self._portal(w["url"], nxt, body)
        elif why == "login":
            self.note(f"signed in to the portal ({status})")
            self.resolved.clear()               # (the portal's answers)
            self.work.insert(0, self._item("GET", check[0], "recheck"))

    def _portal(self, url, nxt, page):
        """a portal's answer: its redirect followed, or its page's form"""
        if nxt:
            self.hops += 1
            if self.hops <= 5:
                self.work.insert(0, self._item("GET", nxt, "portal"))
            return
        self._form(url, page)

    def _form(self, url, page):
        """a sign-in page's form, filled in as its user would: the email
        and password asked for, the terms ticked, its hidden fields kept"""
        m = re.search(rb"<form\b([^>]*)>(.*?)</form>", page, re.S | re.I)
        if not m:
            self.note("the portal's page has no form")
            return
        action = urllib.parse.urljoin(url, attr(m.group(1), "action") or url)
        method = (attr(m.group(1), "method") or "get").upper()
        fields = {}
        for t in re.finditer(rb"<input\b[^>]*>", m.group(2), re.I):
            tag = t.group(0)
            name = attr(tag, "name")
            if not name:
                continue
            typ = (attr(tag, "type") or "text").lower()
            val, low = attr(tag, "value"), name.lower()
            if typ in ("hidden", "submit"):
                if val is not None:
                    fields[name] = val
            elif typ == "checkbox":
                fields[name] = val or "on"
            elif typ == "password" or "pass" in low:
                fields[name] = self.login["password"]
            elif typ == "email" or any(k in low for k in
                                       ("mail", "user", "login", "name")):
                fields[name] = self.login["email"]
            else:
                fields[name] = val or ""
        self.note(f"the portal's form: {', '.join(fields)}")
        body = urllib.parse.urlencode(fields).encode()
        if method == "POST":
            self.work.insert(0, self._item("POST", action, "login", body))
        else:
            self.work.insert(0, self._item(
                "GET", action + ("&" if "?" in action else "?") +
                body.decode(), "login"))

    # ---------------------------------------------------------- receiving
    def receive(self, dst, src, etype, payload):
        try:
            self._receive(dst, src, etype, payload)
        except (IndexError, ValueError, struct.error):
            pass                                # (a malformed packet)

    def _receive(self, dst, src, etype, p):
        if dst != self.mac and dst != BCAST:
            return
        if etype == ETH_ARP and len(p) >= 28:
            op, sha, spa, tpa = struct.unpack_from("!6xH6s4s6x4s", p)
            if spa != ZERO:
                self.arp[spa] = sha
                if spa in self.asked:           # (answered: on with it)
                    self.due = self.now
            if op == 1 and self.ip != ZERO and tpa == self.ip:
                self.outq.append((sha, ETH_ARP, arp(2, self.mac, self.ip, sha,
                                                    spa)))
            return
        if etype != ETH_IP or len(p) < 20 or p[0] >> 4 != 4:
            return
        hl, total = (p[0] & 15) * 4, struct.unpack_from("!H", p, 2)[0]
        proto, s, d, body = p[9], p[12:16], p[16:20], p[hl:total]
        if proto == 17 and len(body) >= 8:
            sp, dp = struct.unpack_from("!HH", body)
            if sp == 67 and dp == 68:
                if self.dhcp != "bound":
                    self._dhcp_in(body[8:])
                return
            if self.dhcp == "bound" and d == self.ip and sp == 53:
                self._dns_in(dp, body[8:])
        elif proto == 6 and self.dhcp == "bound" and d == self.ip:
            self._tcp_in(s, body)


# ------------------------------------------------------------- the network
PORTAL_PAGE = """<!DOCTYPE html>
<html><head><title>Air Test Wi-Fi</title></head><body>
<h1>Welcome to Air Test Wi-Fi</h1>
<p>Sign in to get online.</p>
<form method="post" action="/login">
<input type="hidden" name="token" value="{token}">
<p><input type="email" name="email" placeholder="Email"></p>
<p><input type="password" name="password" placeholder="Password"></p>
<p><label><input type="checkbox" name="terms" value="yes"> I accept the
terms of use</label></p>
<p><input type="submit" value="Connect"></p>
</form>
</body></html>
"""
ONLINE_PAGE = ("<!DOCTYPE html>\n<html><head><title>Online</title></head>"
               "<body><h1>You are online</h1></body></html>\n")
APPLE_SUCCESS = ("<HTML><HEAD><TITLE>Success</TITLE></HEAD>"
                 "<BODY>Success</BODY></HTML>")


def internet(path, host):
    """what the internet answers a GET of @host's @path with: each check's
    own answer, else a small page. (status, headers, body)"""
    if path.startswith("/generate_204"):
        return 204, {}, b""
    if path.startswith("/hotspot-detect"):
        return 200, {"Content-Type": "text/html"}, APPLE_SUCCESS.encode()
    if path.startswith("/connecttest.txt"):
        return 200, {"Content-Type": "text/plain"}, b"Microsoft Connect Test"
    return 200, {"Content-Type": "text/html"}, (
        f"<!DOCTYPE html>\n<html><body><h1>{html.escape(host)}</h1>"
        "</body></html>\n").encode()


class Portal:
    """what a network's web server answers: the internet's answers, or
    (captive) its sign-in page, with every other request redirected to it
    until the client signs in; each sign-in kept (captured)"""

    def __init__(self, name="portal.air.test", ip="", captive=True):
        self.name, self.ip, self.captive = name, ip, captive
        self.through = set()                    # client IPs signed in
        self.captured = []                      # each sign-in's fields
        self.token = f"{random.getrandbits(64):016x}"

    def behind(self, cip):
        return self.captive and cip not in self.through

    def answer(self, method, host, target, body, cip, who):
        """(status, headers, body) for an HTTP request from @cip (@who: its
        MAC, as the network knows it)"""
        host = host.split(":")[0].lower()
        path = urllib.parse.urlsplit(target).path or "/"
        if self.captive and host in (self.name, self.ip):
            if path == "/api":                  # RFC 8908's API
                j = ({"captive": True,
                      "user-portal-url": f"http://{self.name}/login"}
                     if self.behind(cip) else {"captive": False})
                return 200, {"Content-Type": "application/captive+json"}, \
                    json.dumps(j).encode()
            if method == "POST":
                f = urllib.parse.parse_qs(body.decode("utf-8", "replace"))
                got = {k: v[0] for k, v in f.items()}
                self.captured.append({"client": who, "ip": cip, **got})
                self.through.add(cip)
                return 200, {"Content-Type": "text/html"}, ONLINE_PAGE.encode()
            return 200, {"Content-Type": "text/html"}, \
                PORTAL_PAGE.format(token=self.token).encode()
        if self.behind(cip):
            back = urllib.parse.quote(f"http://{host}{target}", safe="")
            return 302, {"Location": f"http://{self.name}/login?dst={back}"}, \
                b""
        return internet(path, host)


def http_response(status, headers, body):
    reason = {200: "OK", 204: "No Content", 302: "Found",
              404: "Not Found"}.get(status, "OK")
    h = f"HTTP/1.0 {status} {reason}\r\n" + "".join(
        f"{k}: {v}\r\n" for k, v in headers.items())
    return (h + f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n"
            ).encode() + body


class Net:
    """the network behind an access point: one host at .1 of its /24 that
    is its clients' router, DHCP server (leases from .100), DNS server and
    web server (Portal: the internet, or a captive portal; @api, its
    RFC 8908 API named in DHCP's option 114). Fed the frames its clients
    send it (receive) and the time (tick); out() gives its own"""

    def __init__(self, mac, portal=False, api=False, prefix=(192, 168, 77),
                 name="portal.air.test"):
        self.mac, self.prefix = mac, bytes(prefix)
        self.ip = self.prefix + b"\x01"
        self.api = api and portal
        self.web = Portal(name, dotted(self.ip), portal)
        self.leases, self.arp, self.conns = {}, {}, {}
        self.outq, self.notes = [], []
        self.ipid = random.getrandbits(16)
        self.now = 0.0

    @property
    def captured(self):
        return self.web.captured

    def out(self):
        q, self.outq = self.outq, []
        return q

    def note(self, what):
        self.notes.append(what)

    def next_due(self):
        return min((c["due"] for c in self.conns.values()), default=1e18)

    def _send(self, mac, src, dst, proto, payload):
        self.ipid = (self.ipid + 1) & 0xffff
        self.outq.append((mac, ETH_IP, ip_packet(src, dst, proto, payload,
                                                 self.ipid)))

    def receive(self, dst, src, etype, payload):
        try:
            self._receive(dst, src, etype, payload)
        except (IndexError, ValueError, struct.error):
            pass

    def _receive(self, dst, src, etype, p):
        if dst != self.mac and dst != BCAST:
            return
        if etype == ETH_ARP and len(p) >= 28:
            op, sha, spa, tpa = struct.unpack_from("!6xH6s4s6x4s", p)
            if spa != ZERO:
                self.arp[spa] = sha
            if op == 1 and tpa == self.ip:
                self.outq.append((sha, ETH_ARP, arp(2, self.mac, self.ip, sha,
                                                    spa)))
            return
        if etype != ETH_IP or len(p) < 20 or p[0] >> 4 != 4:
            return
        hl, total = (p[0] & 15) * 4, struct.unpack_from("!H", p, 2)[0]
        proto, s, d, body = p[9], p[12:16], p[16:20], p[hl:total]
        if proto == 17 and len(body) >= 8:
            sp, dp = struct.unpack_from("!HH", body)
            if dp == 67:
                self._dhcp(body[8:])
            elif dp == 53 and d == self.ip and dst == self.mac:
                self._dns(src, s, sp, body[8:])
        elif proto == 6 and dst == self.mac and s[:3] == self.prefix:
            self.arp.setdefault(s, src)
            self._tcp(src, s, d, body)

    # ---------------------------------------------------------- DHCP
    def _dhcp(self, p):
        if len(p) < 240 or p[0] != 1 or p[236:240] != MAGIC:
            return
        o = dhcp_opts(p[240:])
        kind, mac = o.get(53, b"\x00")[0], bytes(p[28:34])
        ip = self.leases.get(mac)
        if ip is None:
            ip = self.prefix + bytes([100 + len(self.leases) % 150])
            self.leases[mac] = ip
        if kind == 1:                           # a discover: an offer
            reply = 2
        elif kind == 3:                         # a request: ours?
            sid = o.get(54)
            if sid is not None and sid[:4] != self.ip:
                return
            reply = 5 if o.get(50, p[12:16])[:4] == ip else 6
        else:
            return
        o2 = MAGIC + bytes([53, 1, reply, 54, 4]) + self.ip
        if reply != 6:
            o2 += (bytes([51, 4]) + struct.pack("!I", 3600) +
                   bytes([1, 4, 255, 255, 255, 0, 3, 4]) + self.ip +
                   bytes([6, 4]) + self.ip + bytes([15, 8]) + b"air.test")
            if self.api:
                u = f"http://{self.web.name}/api".encode()
                o2 += bytes([114, len(u)]) + u
        yi = ip if reply != 6 else ZERO
        bootp = (bytes([2, 1, 6, 0]) + p[4:8] + b"\x00\x00" + p[10:12] +
                 ZERO + yi + self.ip + ZERO + p[28:44] + bytes(192) + o2 +
                 b"\xff")
        bcast = reply == 6 or p[10] & 0x80      # (as the client asked)
        to_mac, to_ip = (BCAST, ALL) if bcast else (mac, yi)
        self._send(to_mac, self.ip, to_ip, 17, udp(self.ip, to_ip, 67, 68,
                                                   bootp))
        if reply == 5:
            self.arp[ip] = mac
            nm = o.get(12, b"").decode("utf-8", "replace")
            self.note(f"leased {dotted(ip)} to {mac_str(mac)}" +
                      (f" ({nm})" if nm else "") +
                      (", its answers broadcast" if bcast else ""))

    # ---------------------------------------------------------- DNS
    def _dns(self, mac, cip, sport, q):
        if len(q) < 12:
            return
        qid, flags, qd = struct.unpack_from("!HHH", q)
        if flags & 0x8000 or qd != 1:
            return
        name, i = read_name(q, 12)
        qtype = struct.unpack_from("!H", q, i)[0]
        captive = self.web.behind(dotted(cip))
        addr = (self.ip if captive or name == self.web.name
                else fake_ip(name))
        an = (b"\xc0\x0c" + struct.pack("!HHIH", 1, 1, 10 if captive else 300,
                                        4) + addr) if qtype == 1 else b""
        r = (struct.pack("!HHHHHH", qid, 0x8180, 1, 1 if an else 0, 0, 0) +
             q[12:i + 4] + an)
        self._send(mac, self.ip, cip, 17, udp(self.ip, cip, 53, sport, r))
        if an:
            self.note(f"DNS {name} for {dotted(cip)} -> {dotted(addr)}")

    # ---------------------------------------------------------- TCP, HTTP
    def _out_seg(self, key, c, flags, seq, data=b""):
        cip, cport, dip, dport = key
        self._send(c["mac"], dip, cip, 6, tcp(dip, cip, dport, cport, seq,
                                              c["rcv"], flags, data,
                                              MSS if flags & SYN else b""))

    def _tcp(self, mac, s, d, seg):
        if len(seg) < 20:
            return
        sport, dport, seq, ack, off, flags = struct.unpack_from("!HHIIBB",
                                                                seg)
        key, data = (s, sport, d, dport), seg[(off >> 4) * 4:]
        c = self.conns.get(key)
        if flags & RST:
            self.conns.pop(key, None)
            return
        if flags & SYN:
            if dport != 80:                     # (nothing else served)
                self._send(mac, d, s, 6, tcp(d, s, dport, sport, 0, seq + 1,
                                             RST | ACK))
                return
            if c is None:
                c = self.conns[key] = {
                    "mac": mac, "iss": random.getrandbits(32),
                    "rcv": (seq + 1) & M32, "req": b"", "resp": None,
                    "una": 0, "fin": False, "tries": 0,
                    "due": self.now + 1.0, "until": self.now + 30.0}
            self._out_seg(key, c, SYN | ACK, c["iss"])
            return
        if c is None:
            return
        if flags & ACK and c["resp"] is not None:
            n = (ack - c["iss"] - 1) & M32
            if c["una"] < n <= len(c["resp"]) + 1:
                c["una"], c["tries"] = n, 0
        if data:
            if seq == c["rcv"]:
                c["req"] += data
                c["rcv"] = (c["rcv"] + len(data)) & M32
            if c["resp"] is None and self._whole(c["req"]):
                c["resp"] = self._http(key, c)
                self._send_resp(key, c)
            else:
                self._out_seg(key, c, ACK, c["iss"] + 1)
        if flags & FIN and (seq + len(data)) & M32 == c["rcv"]:
            c["rcv"], c["fin"] = (c["rcv"] + 1) & M32, True
            self._out_seg(key, c, ACK, c["iss"] + 1 +
                          (len(c["resp"]) + 1 if c["resp"] is not None else 0))
        if c["fin"] and c["resp"] is not None and \
                c["una"] >= len(c["resp"]) + 1:
            del self.conns[key]                 # (both ends closed)

    @staticmethod
    def _whole(req):
        head, sep, body = req.partition(b"\r\n\r\n")
        if not sep:
            return False
        _, hdrs, _ = http_head(req)
        return len(body) >= int(hdrs.get("content-length", "0") or 0)

    def _send_resp(self, key, c):
        """its answer from the first byte not yet acknowledged, then its
        FIN"""
        r = c["resp"]
        for at in range(min(c["una"], len(r)), len(r), 1400):
            self._out_seg(key, c, PSH | ACK, c["iss"] + 1 + at,
                          r[at:at + 1400])
        self._out_seg(key, c, FIN | ACK, c["iss"] + 1 + len(r))
        c["due"] = self.now + 1.0

    def _http(self, key, c):
        first, hdrs, body = http_head(c["req"])
        method, target = (first + ["", ""])[:2]
        host = hdrs.get("host", dotted(key[2]))
        status, h, page = self.web.answer(method, host, target, body,
                                          dotted(key[0]), mac_str(c["mac"]))
        self.note(f"HTTP {method} {host}{target} from {dotted(key[0])} -> "
                  f"{status}" + (f" {h['Location']}" if "Location" in h
                                 else ""))
        if method == "POST" and self.web.captured and \
                self.web.captured[-1]["ip"] == dotted(key[0]):
            got = self.web.captured[-1]
            self.note(f"a sign-in from {got['client']}: " + ", ".join(
                f"{k}={v}" for k, v in got.items()
                if k not in ("client", "ip")))
        return http_response(status, h, page)

    def tick(self, now):
        """its answers not yet acknowledged, again (a connection given up
        in time)"""
        self.now = now
        for key, c in list(self.conns.items()):
            if now >= c["until"]:
                del self.conns[key]
            elif c["resp"] is not None and now >= c["due"] and \
                    c["una"] < len(c["resp"]) + 1:
                c["tries"] += 1
                self._send_resp(key, c)
            elif now >= c["due"]:
                c["due"] = now + 1.0


# ------------------------------------------------------------- self-test
def wire(net, hosts, t1=40.0):
    """@hosts and @net on one wire, the time simulated: each frame one
    sends, the others receive"""
    t = 0.0
    while t < t1:
        for h in hosts:
            h.tick(t)
        net.tick(t)
        for _ in range(64):
            moved = False
            for h in hosts:
                for dst, et, p in h.out():
                    moved = True
                    net.receive(dst, h.mac, et, p)
                    for o in hosts:
                        if o is not h:
                            o.receive(dst, h.mac, et, p)
            for dst, et, p in net.out():
                moved = True
                for h in hosts:
                    h.receive(dst, net.mac, et, p)
            if not moved:
                break
        t += 0.05


def selftest():
    random.seed(7)
    ok = True

    def check(what, cond):
        nonlocal ok
        ok &= bool(cond)
        print(f"  {'ok  ' if cond else 'FAIL'}  {what}")

    h = bytes.fromhex("450000730000400040110000c0a80001c0a800c7")
    check("the Internet checksum: an IPv4 header's (0xb861)",
          csum(h) == 0xb861)
    a, b = bytes([10, 0, 0, 1]), bytes([10, 0, 0, 2])
    u = udp(a, b, 1234, 53, b"odd")
    check("... and a UDP datagram's, through its pseudo-header (sums to "
          "zero)", csum(a + b + struct.pack("!BBH", 0, 17, len(u)) + u) == 0)
    m = bytes(12) + dns_name("www.air.test") + b"\xc0\x0c"
    check("a DNS name, plain and compressed",
          read_name(m, 12) == ("www.air.test", 26) and
          read_name(m, 26) == ("www.air.test", 28))

    kinds = ("android", "windows", "apple")
    mac = lambda i: bytes([0x06, 0x4f, 0x4d, 0, 0, i + 1])
    login = lambda i: {"email": f"user{i}@air.test",
                       "password": f"user{i}-wifi"}

    net = Net(b"\x02\x00\x00\x50\x4f\x4d")
    hosts = [Host(mac(i), f"sim-{i}", k, login(i))
             for i, k in enumerate(kinds)]
    wire(net, hosts)
    check("the internet: each kind of client leases an address (Windows' "
          "answers broadcast, as it asks), resolves its check's host and "
          "finds the internet (Android's 204, Windows' and Apple's pages)",
          all(x.found == "internet" and x.ip[:3] == net.prefix
              for x in hosts) and len(net.leases) == 3 and
          any("broadcast" in n for n in net.notes))

    net = Net(b"\x02\x00\x00\x50\x4f\x4d", portal=True)
    hosts = [Host(mac(i), f"sim-{i}", k, login(i))
             for i, k in enumerate(kinds)]
    wire(net, hosts)
    got = {c["client"]: c for c in net.captured}
    check("a captive portal: each finds it (its check redirected), loads its "
          "sign-in page, submits its form, and is then through",
          all(x.found == "through" for x in hosts))
    check("... the portal has each one's email and password, its terms "
          "accepted and its token back",
          all(got.get(mac_str(mac(i)), {}).get("email") == login(i)["email"]
              and got[mac_str(mac(i))].get("password") == login(i)["password"]
              and got[mac_str(mac(i))].get("terms") == "yes" and
              got[mac_str(mac(i))].get("token") == net.web.token
              for i in range(3)))

    net = Net(b"\x02\x00\x00\x50\x4f\x4d", portal=True, api=True)
    hosts = [Host(mac(0), "sim-0", "android", login(0))]
    wire(net, hosts)
    check("a portal with its API named by DHCP (RFC 8910): the client asks "
          "the API, goes to its user-portal-url and signs in",
          hosts[0].found == "through" and
          any("its portal's API: captive" in n for n in hosts[0].notes) and
          len(net.captured) == 1)
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(selftest())
