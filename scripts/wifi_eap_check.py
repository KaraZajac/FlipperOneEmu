#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks WPA2-Enterprise on the shared Wi-Fi air, as a Flipper One's
monitor hears it: the medium's own 802.1X network (scripts/wifi_air.py
--beacon-security wpa2-eap) and its clients authenticating. On a running
Flipper One.

    scripts/wifi_eap_check.py [--keep] [--out DIR]

It starts a device with the shared air (`run --wifi-air`), runs the medium
with its enterprise network on channel 6 and three clients (PEAP, PEAP and
EAP-TTLS; the first checks the server, the others do not), puts the chip in
monitor mode on channel 6 (the scan's DROP_OTHER_UC cleared, as FlipCTL's
claim does), and reads the air off it (scripts/wifi_sniff.py):
 - each client's EAP identity in the clear: the outer one, anonymous@air.test
   (the real one goes inside the tunnel);
 - the methods on the air: PEAP's and EAP-TTLS's exchanges (their TLS), and
   an EAP-TTLS client's NAK of the PEAP offered first;
 - each client's EAP-Success, then its 4-way handshake (messages 1 to 4),
   then its data protected.
That is what a red module captures from (who, by which method) and a blue
one watches. The medium's own self-test (`wifi_air.py --selftest`) has an
evil twin among them; on the device the twin is POMEGRANATE's.

Needs a Flipper OS build (scripts/fetch_os.py). Standard library only.
"""
import argparse
import os
import pathlib
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import smoke_test as st                 # noqa: E402  (Checks, LAUNCHER, ROOT)
from linux_check import Console, sniffed               # noqa: E402
from wifi_air_check import send_script, sniffing        # noqa: E402

ROOT = st.ROOT
W = "wlx000ce7464f02"                   # the MT7921's interface
SIM = [f"06:4f:4d:00:00:0{i + 1}" for i in range(3)]   # the clients' MACs
AP = "02:00:00:50:4f:4d"                # the medium's network


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true",
                    help="keep the device afterwards")
    ap.add_argument("--out", help="where any output goes (default: temp)")
    args = ap.parse_args()

    check = st.Checks()
    t0 = time.time()
    name = f"wifieap-{os.getpid()}"
    d = ROOT / "devices" / name
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-wifieap-"))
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
        con = Console(d / "linux.sock")
        check("Flipper OS reaches its console", con.ready(600))
        setup = (f"sudo rfkill unblock wifi; sudo nmcli dev set {W} managed "
                 f"no; sudo ip link set {W} down; sudo iw phy phy0 interface "
                 f"add mon0 type monitor flags control otherbss; sudo ip link "
                 f"set mon0 up; sudo iw dev mon0 set channel 6; iw dev mon0 "
                 f"info | grep -o 'type monitor'")
        check("a monitor on the chip, channel 6",
              (con.run(setup, 60) or []) == ["type monitor"])
        sniff = send_script(con, "wifi_sniff.py")

        # the medium's enterprise network and its clients, from now: the
        # monitor hears them authenticate. The scan's DROP_OTHER_UC (bit 18
        # of the RX filter at 0x820e5000) cleared as FlipCTL's wifi-monitor
        # claim does, just before, so the chip hears unicast between others
        # (the monitor listening first: a client authenticates within a
        # second or two of the medium's start)
        dbg = "/sys/kernel/debug/ieee80211/phy0/mt76"
        con.run(f"echo $((0x820e5000)) | sudo tee {dbg}/regidx >/dev/null; "
                f"v=$(sudo cat {dbg}/regval); echo $((v & ~0x40000)) | sudo "
                f"tee {dbg}/regval >/dev/null; (sudo python3 {sniff} mon0 20 "
                f"> /tmp/eap-air.txt 2>&1 &)", 30)
        sniffing(con, "/tmp/eap-air.txt")
        mlog = open(d / "wifi-air.log", "w")
        medium = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "wifi_air.py"), "-n",
             name, "--beacon-security", "wpa2-eap", "--clients", "3",
             "--beacon-channel", "6"], stdout=mlog, stderr=subprocess.STDOUT)
        time.sleep(20)
        rep = []                                # (its report, once it ends:
        for _ in range(15):                     # it writes it all at its end)
            rep = con.run("cat /tmp/eap-air.txt", 30) or []
            if any(x.startswith("frames ") for x in rep):
                break
            time.sleep(2)
        (out / "eap-air.txt").write_text("\n".join(rep) + "\n")
        air = sniffed(rep)
        e = air["eapol"]

        idents = {a: n for a, n in air["identity"].items() if a in SIM}
        check("each client's EAP identity is heard in the clear, the outer "
              "one (anonymous@air.test; the real one in the tunnel)",
              len(idents) == 3 and
              set(idents.values()) == {"anonymous@air.test"}, str(idents))
        peap = [a for a in SIM if e.get((a, "eap-peap"), 0) >= 3]
        ttls = [a for a in SIM if e.get((a, "eap-ttls"), 0) >= 3]
        check("PEAP's and EAP-TTLS's exchanges on the air (their TLS), and "
              "the EAP-TTLS client's NAK of the PEAP offered first",
              len(peap) == 2 and len(ttls) == 1 and
              e.get((ttls[0], "eap-nak"), 0) >= 1 if ttls else False,
              f"peap={peap} ttls={ttls}")
        ok = [a for a in SIM if e.get((AP, "eap-success"), 0) >= 3 and
              all(e.get((a, m), 0) >= 1 for m in ("m2", "m4"))]
        check("each authenticates (EAP-Success), then its 4-way handshake "
              "(messages 1 to 4), then its data protected",
              e.get((AP, "eap-success"), 0) >= 3 and
              e.get((AP, "m1"), 0) >= 3 and e.get((AP, "m3"), 0) >= 3 and
              len(ok) == 3 and
              all(air["from"].get((a, "protected"), 0) >= 1 for a in SIM),
              f"eapol={sorted(e.items())}")
    finally:
        if medium:
            medium.terminate()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
    if not args.keep and d.is_dir() and d.name.startswith("wifieap-"):
        import shutil
        shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
