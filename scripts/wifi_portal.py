#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""A captive portal on a Flipper One's own access point, out of Linux's
sockets: a DHCP server, a DNS server that answers every name with itself,
and a web server that sends every request to its sign-in page until the
client signs in (air_ip.Portal: the same answers the shared air's medium
gives). Runs on the device, on the AP's interface once it has an address
(wpa_supplicant's AP mode brings up no DHCP or DNS of its own):

    sudo python3 wifi_portal.py IFACE ADDRESS [--name NAME] [--internet]
                                [--seconds N]

with air_ip.py beside it. --internet serves no portal: each OS's
captive-portal check answered as the internet answers it. It writes what it
does, a line each:

    ready ADDRESS
    lease IP MAC NAME
    dns IP NAME
    http IP METHOD HOST PATH STATUS
    signin IP MAC FIELD=VALUE...

A stand-in for POMEGRANATE's own portal, and what scripts/wifi_portal_check.py
runs against the medium's clients. Standard library only.
"""
import argparse
import http.server
import os
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import air_ip as ai                     # noqa: E402

SO_BINDTODEVICE = getattr(socket, "SO_BINDTODEVICE", 25)
lock = threading.Lock()


def say(line):
    with lock:
        print(line, flush=True)


def dhcp_server(s, addr, leases):
    """leases from .100 of ADDRESS's /24, its answers broadcast (as a
    socket can send them to a client with no address yet)"""
    me = ai.parse_ip(addr)
    while True:
        p, _ = s.recvfrom(4096)
        if len(p) < 240 or p[0] != 1 or p[236:240] != ai.MAGIC:
            continue
        o = ai.dhcp_opts(p[240:])
        kind, mac = o.get(53, b"\x00")[0], bytes(p[28:34])
        ip = leases.get(mac)
        if ip is None:
            ip = me[:3] + bytes([100 + len(leases) % 150])
            leases[mac] = ip
        if kind == 1:
            reply = 2
        elif kind == 3:
            sid = o.get(54)
            if sid is not None and sid[:4] != me:
                continue
            reply = 5 if o.get(50, p[12:16])[:4] == ip else 6
        else:
            continue
        o2 = ai.MAGIC + bytes([53, 1, reply, 54, 4]) + me
        if reply != 6:
            o2 += (bytes([51, 4]) + struct.pack("!I", 3600) +
                   bytes([1, 4, 255, 255, 255, 0, 3, 4]) + me +
                   bytes([6, 4]) + me)
        yi = ip if reply != 6 else ai.ZERO
        bootp = (bytes([2, 1, 6, 0]) + p[4:8] + b"\x00\x00" + p[10:12] +
                 ai.ZERO + yi + me + ai.ZERO + p[28:44] + bytes(192) + o2 +
                 b"\xff")
        s.sendto(bootp, ("255.255.255.255", 68))
        if reply == 5:
            nm = o.get(12, b"").decode("utf-8", "replace") or "-"
            say(f"lease {ai.dotted(ip)} {ai.mac_str(mac)} {nm}")


def dns_server(s, addr):
    """every name: ADDRESS (a portal's DNS; ten seconds to live)"""
    me = ai.parse_ip(addr)
    while True:
        q, peer = s.recvfrom(4096)
        try:
            qid, flags, qd = struct.unpack_from("!HHH", q)
            if flags & 0x8000 or qd != 1:
                continue
            name, i = ai.read_name(q, 12)
            qtype = struct.unpack_from("!H", q, i)[0]
        except (IndexError, ValueError, struct.error):
            continue
        an = (b"\xc0\x0c" + struct.pack("!HHIH", 1, 1, 10, 4) + me
              if qtype == 1 else b"")
        s.sendto(struct.pack("!HHHHHH", qid, 0x8180, 1, 1 if an else 0, 0, 0)
                 + q[12:i + 4] + an, peer)
        if an:
            say(f"dns {peer[0]} {name}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("iface", help="the AP's interface")
    ap.add_argument("address", help="its address (a /24 the clients lease "
                    "from, .100 up)")
    ap.add_argument("--name", default="portal.air.test",
                    help="the portal's own host name")
    ap.add_argument("--internet", action="store_true",
                    help="no portal: the internet's answers")
    ap.add_argument("--seconds", type=float, default=0,
                    help="stop after this long (0: never)")
    args = ap.parse_args()

    leases = {}                                 # MAC -> IP
    portal = ai.Portal(args.name, args.address, not args.internet)

    class Web(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.0"

        def _serve(self, body=b""):
            cip = self.client_address[0]
            host = self.headers.get("Host", args.address)
            mac = next((ai.mac_str(m) for m, i in leases.items()
                        if ai.dotted(i) == cip), "-")
            with lock:
                status, hdrs, page = portal.answer(self.command, host,
                                                   self.path, body, cip, mac)
                got = (portal.captured[-1] if self.command == "POST" and
                       portal.captured else None)
            self.send_response(status)
            for k, v in hdrs.items():
                self.send_header(k, v)
            self.send_header("Content-Length", str(len(page)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(page)
            say(f"http {cip} {self.command} {host} {self.path} {status}")
            if got and got["ip"] == cip:
                say(f"signin {cip} {mac} " + " ".join(
                    f"{k}={v}" for k, v in got.items()
                    if k not in ("client", "ip")))

        def do_GET(self):
            self._serve()

        def do_POST(self):
            n = int(self.headers.get("Content-Length", "0") or 0)
            self._serve(self.rfile.read(n))

        def log_message(self, *a):
            pass

    # its sockets bound before it says it is ready (a failure: an error)
    dhcp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dhcp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    dhcp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    dhcp.setsockopt(socket.SOL_SOCKET, SO_BINDTODEVICE, args.iface.encode())
    dhcp.bind(("", 67))
    dns = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dns.bind((args.address, 53))
    web = http.server.ThreadingHTTPServer((args.address, 80), Web)
    for f, a in ((dhcp_server, (dhcp, args.address, leases)),
                 (dns_server, (dns, args.address)),
                 (web.serve_forever, ())):
        threading.Thread(target=f, args=a, daemon=True).start()
    say(f"ready {args.address}")
    t1 = time.time() + args.seconds
    while not args.seconds or time.time() < t1:
        time.sleep(0.5)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
