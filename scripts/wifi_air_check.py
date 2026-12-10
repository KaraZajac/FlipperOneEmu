#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks the shared Wi-Fi air (`run --wifi-air`, scripts/wifi_air.py): the
chip hears what is put on the medium (the test network and its clients) and
the medium hears what the chip transmits. On a running Flipper One.

    scripts/wifi_air_check.py [--keep] [--out DIR]

It starts a device with the air, runs wifi_air.py as the medium (a test
network and a few reactive clients on channel 6), puts the chip in monitor
mode on channel 6, and:
 - reads the air off the monitor (scripts/wifi_sniff.py, as the Wi-Fi Scanner
   app does): the medium's beacon is heard, its SSID POMEGRANATE-TEST;
 - injects a probe request out of the monitor interface: the medium sees it,
   the frame the chip transmitted, on channel 6;
 - clears the scan's DROP_OTHER_UC (as FlipCTL's monitor claim does) and
   hears the clients populate the air: several probing, joined, carrying
   data to the AP, each naming what it is in its WPS element;
 - injects a deauthentication at one client: it drops and handshakes back in
   (its re-authentication and re-association show on the medium).

Needs a Flipper OS build (scripts/fetch_os.py). Standard library only.
"""
import argparse
import base64
import os
import pathlib
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import smoke_test as st                 # noqa: E402  (Checks, LAUNCHER, ROOT)
from linux_check import Console, sniffed, os_build   # noqa: E402

ROOT = st.ROOT
TEST_SSID = "POMEGRANATE-TEST"
TEST_BSSID = "02:00:00:50:4f:4d"
W = "wlx000ce7464f02"                   # the MT7921's interface


def send_script(con, name):
    """send a scripts/ file into the guest as /tmp/<name>, base64 over the
    console; return its guest path"""
    blob = base64.b64encode((ROOT / "scripts" / name).read_bytes()).decode()
    con.run(f"rm -f /tmp/{name}.b64", 30)
    for k in range(0, len(blob), 2000):
        con.run(f"echo {blob[k:k + 2000]} >> /tmp/{name}.b64", 30)
    con.run(f"base64 -d /tmp/{name}.b64 > /tmp/{name}", 30)
    return f"/tmp/{name}"


def sniffing(con, path, timeout=60):
    """wait for a wifi_sniff.py started in the background (its output to
    @path in the guest) to listen: what goes on the air after this, it hears
    (its Python's start in the guest takes longer, the host loaded, than the
    medium's clients take to authenticate)"""
    return st.until(lambda: any(line.startswith("listening") for line in
                                con.run(f"cat {path}", 30) or []),
                    timeout, 0.5)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true",
                    help="keep the device afterwards")
    ap.add_argument("--out", help="where any output goes (default: temp)")
    args = ap.parse_args()
    if os_build() is None:
        sys.exit("no Flipper OS build: run scripts/fetch_os.py")

    check = st.Checks()
    t0 = time.time()
    name = f"wifiair-{os.getpid()}"
    d = ROOT / "devices" / name
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-wifiair-"))
    out.mkdir(parents=True, exist_ok=True)
    if d.exists():
        sys.exit(f"{d} is there already")
    medium = None

    run = [sys.executable, str(st.LAUNCHER), "run", "-n", name, "--detach",
           "--linux", "--wifi-air", "--kernel-args",
           "systemd.mask=serial-getty@flipserial0.service"]
    if subprocess.run(run).returncode:
        sys.exit("the device did not start")
    try:
        # the medium: the relay, and a test network beaconing on channel 6
        mlog = open(d / "wifi-air.log", "w")
        medium = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "wifi_air.py"), "-n",
             name, "--beacon-channel", "6", "--beacon-ssid", TEST_SSID],
            stdout=mlog, stderr=subprocess.STDOUT)

        con = Console(d / "linux.sock")
        check("Flipper OS reaches its console", con.ready(600))

        # a monitor on the chip's phy, channel 6 (as FlipCTL's claim makes it)
        setup = (f"sudo rfkill unblock wifi; sudo nmcli dev set {W} managed "
                 f"no; sudo ip link set {W} down; sudo iw phy phy0 interface "
                 f"add mon0 type monitor flags control otherbss; sudo ip link "
                 f"set mon0 up; sudo iw dev mon0 set channel 6; iw dev mon0 "
                 f"info | grep -o 'type monitor'")
        check("a monitor on the chip, channel 6",
              (con.run(setup, 60) or []) == ["type monitor"])

        # what it hears: the medium's beacon, read off a packet socket
        sniff = send_script(con, "wifi_sniff.py")
        heard = sniffed(con.run(f"sudo python3 {sniff} mon0 3", 60) or [])
        check(f"the medium's frames are heard: its beacon <{TEST_SSID}> on "
              "channel 6 (RX, the air -> the chip)",
              heard["bss"].get(TEST_BSSID) == TEST_SSID and
              heard["beacons"].get(TEST_BSSID, 0) >= 10 and
              2437 in heard["freq"], str(heard.get("bss")))

        # a frame the chip transmits reaches the medium (TX, the chip -> air)
        inj = ("import socket,struct\n"
               "rt=b'\\x00\\x00\\x08\\x00\\x00\\x00\\x00\\x00'\n"
               "f=struct.pack('<H',0x0040)+b'\\x00\\x00'+b'\\xff'*6+"
               "b'\\x02\\x11\\x22\\x33\\x44\\x55'+b'\\xff'*6+b'\\x00\\x00'\n"
               "f+=bytes([0,6])+b'POM-TX'+bytes([1,4,0x82,0x84,0x8b,0x96])\n"
               "s=socket.socket(socket.AF_PACKET,socket.SOCK_RAW)\n"
               "s.bind(('mon0',0))\n"
               "[s.send(rt+f) for _ in range(5)]\n"
               "print('SENT')\n")
        b = base64.b64encode(inj.encode()).decode()
        con.run(f"echo {b} | base64 -d | sudo timeout 10 python3 -", 30)
        time.sleep(1)
        mlog.flush()
        log = (d / "wifi-air.log").read_text()
        check("a frame the chip transmits reaches the medium: its probe "
              "request <POM-TX> on channel 6 (TX, the chip -> the air)",
              log.count("probe-req <POM-TX>") >= 3 and "ch6" in log,
              "; ".join(l.strip() for l in log.splitlines()
                        if "POM-TX" in l)[:200])

        # the test network's clients at work. Clear the scan's DROP_OTHER_UC
        # (bit 18 of the RX filter at 0x820e5000) as FlipCTL's wifi-monitor
        # claim does, so the chip hears unicast between other stations
        dbg = "/sys/kernel/debug/ieee80211/phy0/mt76"
        SIM = [f"06:4f:4d:00:00:0{i + 1}" for i in range(3)]   # their MACs
        air = sniffed(con.run(
            f"echo $((0x820e5000)) | sudo tee {dbg}/regidx >/dev/null; "
            f"v=$(sudo cat {dbg}/regval); echo $((v & ~0x40000)) | sudo tee "
            f"{dbg}/regval >/dev/null; sudo python3 {sniff} mon0 8", 60) or [])
        senders = {a for a, _k in air["from"] if a in SIM}
        probes = sum(n for (a, k), n in air["from"].items() if k == "probe")
        check("the test network's clients populate the air: several devices "
              "probing, joined and carrying data to the AP, each naming what "
              "it is (RX, the air -> the chip, unicast let in)",
              air["bss"].get(TEST_BSSID) == TEST_SSID and
              len(senders) >= 2 and air["to"].get(TEST_BSSID, 0) >= 3 and
              probes >= 2 and
              bool(set(air["name"].values()) & {"Phone", "Laptop", "Tablet"}),
              f"clients={sorted(senders)} to-ap={air['to'].get(TEST_BSSID, 0)}"
              f" probes={probes} names={air['name']}")

        # a deauthentication at one client (sim-0, 06:4f:4d:00:00:01): it
        # drops and handshakes back in, which the medium records; the
        # monitor listening through it (its rejoin's IP, in the clear)
        before = (d / "wifi-air.log").read_text()
        con.run(f"(sudo python3 {sniff} mon0 14 > /tmp/rejoin-air.txt 2>&1 "
                "&)", 30)
        time.sleep(1)
        dea = ("import socket,struct\n"
               "rt=b'\\x00\\x00\\x08\\x00\\x00\\x00\\x00\\x00'\n"
               "f=struct.pack('<H',0x00c0)+b'\\x00\\x00'+"
               "b'\\x06\\x4f\\x4d\\x00\\x00\\x01'+"
               "b'\\x02\\x00\\x00\\x50\\x4f\\x4d'*2+b'\\x00\\x00'+"
               "struct.pack('<H',7)\n"
               "s=socket.socket(socket.AF_PACKET,socket.SOCK_RAW)\n"
               "s.bind(('mon0',0))\n"
               "[s.send(rt+f) for _ in range(5)]\n"
               "print('SENT')\n")
        b = base64.b64encode(dea.encode()).decode()
        con.run(f"echo {b} | base64 -d | sudo timeout 10 python3 -", 30)
        time.sleep(14)
        mlog.flush()
        lines = (d / "wifi-air.log").read_text()[len(before):].splitlines()
        check("a deauthentication at one client drops it and it handshakes "
              "back in: its re-authentication and re-association on the air "
              "(the chip's deauth -> the client -> the chip)",
              any("deauth" in l for l in lines) and
              any("sim-0" in l and l.rstrip().endswith("auth")
                  for l in lines) and
              any("sim-0" in l and "assoc-req" in l for l in lines),
              "; ".join(l.strip() for l in lines if "sim-0" in l)[-200:])
        ip = sniffed(con.run("cat /tmp/rejoin-air.txt", 30) or [])
        s0 = SIM[0]
        check("its clients' IP is in the clear on the open network, to the "
              "monitor: sim-0's rejoin (its DHCP host name, its captive-"
              "portal check's lookup and GET of generate_204), the others' "
              "lookups in the background",
              ip["dhcp"].get(s0) == "sim-0" and
              (s0, "connectivitycheck.gstatic.com") in ip["dns"] and
              (s0, "GET", "connectivitycheck.gstatic.com",
               "/generate_204") in ip["http"] and
              len({a for a, _ in ip["dns"]}) >= 2,
              f"dhcp={ip['dhcp']} dns={sorted(ip['dns'])[:6]} "
              f"http={sorted(ip['http'])}")
    finally:
        if medium:
            medium.terminate()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
    if not args.keep and d.is_dir() and d.name.startswith("wifiair-"):
        import shutil
        shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
