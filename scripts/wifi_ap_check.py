#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks the device as an access point (the MT7921's beacon offload): a host
AP on the chip beacons onto the shared air, and a client joins through it. On
a running Flipper One.

    scripts/wifi_ap_check.py [--keep] [--out DIR]

It starts a device with the shared Wi-Fi air (`run --wifi-air`), runs
scripts/wifi_air.py as the medium with one client and no network of its own
(`--no-beacon --clients 1`), brings up an open access point on the chip
(wpa_supplicant's AP mode, as hostapd would; channel 6, SSID POMEGRANATE-AP),
and:
 - the chip beacons POMEGRANATE-AP onto the air: the medium hears it (the
   firmware's offloaded beacon, transmitted on the AP's channel);
 - the medium's client joins it, and the join goes through to the host: the
   station is associated (iw station dump, wpa_cli), and its authentication
   and association requests, and the host's responses, are on the air.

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
from linux_check import Console, os_build              # noqa: E402

ROOT = st.ROOT
W = "wlx000ce7464f02"                   # the MT7921's interface
AP_SSID = "POMEGRANATE-AP"
SIM0 = "06:4f:4d:00:00:01"              # wifi_air.py's first client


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
    name = f"wifiap-{os.getpid()}"
    d = ROOT / "devices" / name
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-wifiap-"))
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
        # the medium: one client, no network of the medium's own (so the
        # client joins the device's AP, nothing else)
        mlog = open(d / "wifi-air.log", "w")
        medium = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "wifi_air.py"), "-n",
             name, "--no-beacon", "--clients", "1", "--beacon-channel", "6"],
            stdout=mlog, stderr=subprocess.STDOUT)

        con = Console(d / "linux.sock")
        check("Flipper OS reaches its console", con.ready(600))

        # an open AP on the chip, channel 6 (wpa_supplicant AP mode, as
        # hostapd would; hostapd is not in the image, the driver path is one)
        conf = ('ctrl_interface=/var/run/wpa_supplicant\\n'
                f'network={{\\n ssid="{AP_SSID}"\\n mode=2\\n'
                ' frequency=2437\\n key_mgmt=NONE\\n}\\n')
        apinfo = con.run(
            f"sudo nmcli dev set {W} managed no 2>/dev/null; "
            f"printf '{conf}' | sudo tee /tmp/ap.conf >/dev/null; "
            f"sudo wpa_supplicant -B -i {W} -c /tmp/ap.conf -f /tmp/wpa.log; "
            f"sleep 2; iw dev {W} info | grep -oE 'type AP'", 60) or []
        time.sleep(3)
        mlog.flush()
        bcns = (d / "wifi-air.log").read_text().count(f"beacon <{AP_SSID}>")
        check("the chip is an access point and beacons it onto the air: "
              f"<{AP_SSID}> on channel 6 (TX, the chip -> the air)",
              apinfo == ["type AP"] and bcns >= 20, f"type={apinfo} "
              f"beacons={bcns}")

        # the medium's client joins it, through the host: it shows up as an
        # associated station (give it time to hear the beacon and handshake;
        # in all_sta the flags line follows the station's MAC)
        flags, assoc = "", False
        for _ in range(10):
            time.sleep(2)
            r = con.run(f"sudo wpa_cli -i {W} all_sta 2>/dev/null", 30) or []
            for i, l in enumerate(r):
                if l.strip() == SIM0 and i + 1 < len(r) and \
                        "ASSOC" in r[i + 1]:
                    flags, assoc = r[i + 1], True
            if "AUTHORIZED" in flags:
                break
        dump = con.run(f"sudo iw dev {W} station dump | grep -oE '{SIM0}' | "
                       f"head -1", 30) or []
        check("a client joins the AP through the host: it is an associated "
              "station, authorized (its port open: no WPS enrolment asked "
              "for) (wpa_cli, iw station dump) (the air -> the chip -> the "
              "host)",
              assoc and "AUTHORIZED" in flags and dump == [SIM0],
              f"flags={flags} dump={dump}")

        # the join went over the air: the client's association request and
        # the host's response both show on the medium
        mlog.flush()
        log = (d / "wifi-air.log").read_text()
        lines = log.splitlines()
        check("the join is carried on the air: the client's association "
              "request and the host's association response are both on the "
              "medium",
              any("sim-0" in l and "assoc-req" in l for l in lines) and
              any("assoc-resp" in l for l in lines),
              "; ".join(l.strip() for l in lines
                        if "assoc" in l)[-200:])
    finally:
        if medium:
            medium.terminate()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
    if not args.keep and d.is_dir() and d.name.startswith("wifiap-"):
        import shutil
        shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
