#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks the shared Wi-Fi air's clients speaking IP against a device's own
network: the device an access point (wpa_supplicant's AP mode) with a
captive portal on it (scripts/wifi_portal.py: DHCP, DNS and the web out of
Linux's own sockets, its TCP Linux's), the medium's three clients
(scripts/wifi_air.py, nothing of its own: Android, Windows, Apple) joining
it. On a running Flipper One.

    scripts/wifi_portal_check.py [--security open|wpa2] [--keep] [--out DIR]

 - the chip beacons the portal's network (POMEGRANATE-PORTAL, channel 6);
 - each client leases an address from it (Linux's DHCP answers broadcast:
   group frames through the chip, ciphered under the GTK on WPA2) and
   resolves its OS's check host through its DNS;
 - each one's check is redirected (its TCP against Linux's), and it finds
   a captive portal;
 - each loads the sign-in page and submits its form: the portal has each
   one's email and password;
 - each checks again and is through.

That is what an evil twin's portal (POMEGRANATE's) gets from the air's
clients. Needs a Flipper OS build (scripts/fetch_os.py). Standard library
only.
"""
import argparse
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import smoke_test as st                 # noqa: E402  (Checks, LAUNCHER, ROOT)
from linux_check import Console        # noqa: E402
from wifi_air_check import send_script                  # noqa: E402

ROOT = st.ROOT
W = "wlx000ce7464f02"                   # the MT7921's interface
SSID, PSK = "POMEGRANATE-PORTAL", "portal-secret"
ADDR = "10.66.0.1"                      # the portal's, on the AP's interface
SIMS = {f"sim-{i}": f"06:4f:4d:00:00:0{i + 1}" for i in range(3)}
LOGIN = {SIMS[f"sim-{i}"]: {"email": f"user{i}@air.test",
                            "password": f"user{i}-wifi"} for i in range(3)}
HOSTS = {"connectivitycheck.gstatic.com", "www.msftconnecttest.com",
         "captive.apple.com"}           # their OSes' check hosts


def notes(path):
    """the medium's clients' notes: name -> [what each noted]"""
    out = {n: [] for n in SIMS}
    for line in path.read_text().splitlines():
        who, sep, what = line.strip().partition(" note: ")
        if sep and who in out:
            out[who].append(what)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--security", choices=("open", "wpa2"), default="open",
                    help="the device's network (open unless told)")
    ap.add_argument("--keep", action="store_true",
                    help="keep the device afterwards")
    ap.add_argument("--out", help="where its logs go (default: temp)")
    args = ap.parse_args()
    wpa2 = args.security == "wpa2"

    check = st.Checks()
    t0 = time.time()
    name = f"wifiportal-{os.getpid()}"
    d = ROOT / "devices" / name
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-wifiportal-"))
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

        # the AP (wpa_supplicant's AP mode, channel 6), its address, and the
        # portal on it, before any client comes
        sec = (' key_mgmt=WPA-PSK\\n proto=RSN\\n pairwise=CCMP\\n'
               f' group=CCMP\\n psk="{PSK}"\\n' if wpa2 else
               ' key_mgmt=NONE\\n')
        conf = ('ctrl_interface=/var/run/wpa_supplicant\\n'
                f'network={{\\n ssid="{SSID}"\\n mode=2\\n'
                ' frequency=2437\\n' + sec + '}\\n')
        apinfo = con.run(
            f"sudo nmcli dev set {W} managed no 2>/dev/null; "
            f"printf '{conf}' | sudo tee /tmp/ap.conf >/dev/null; "
            f"sudo wpa_supplicant -B -i {W} -c /tmp/ap.conf -f /tmp/wpa.log; "
            f"sleep 2; sudo ip addr add {ADDR}/24 dev {W}; "
            f"iw dev {W} info | grep -oE 'type AP'", 60) or []
        send_script(con, "air_ip.py")
        portal = send_script(con, "wifi_portal.py")
        con.run(f"(sudo python3 {portal} {W} {ADDR} --seconds 300 "
                "> /tmp/portal.txt 2>&1 &)", 30)
        plog = []
        for _ in range(20):
            time.sleep(1)
            plog = con.run("cat /tmp/portal.txt", 30) or []
            if any(x.startswith("ready ") for x in plog):
                break
        check(f"a{' WPA2' if wpa2 else 'n open'} access point on the chip "
              "and a captive portal on it (Linux's sockets: DHCP, DNS, the "
              f"web at {ADDR})",
              apinfo == ["type AP"] and f"ready {ADDR}" in plog,
              f"type={apinfo} portal={plog[-4:]}")

        # the medium's clients, nothing of its own: they join the device's
        mlog = open(d / "wifi-air.log", "w")
        cmd = [sys.executable, str(ROOT / "scripts" / "wifi_air.py"), "-n",
               name, "--no-beacon", "--clients", "3", "--beacon-channel", "6"]
        if wpa2:
            cmd += ["--client-psk", f"{SSID}={PSK}"]
        medium = subprocess.Popen(cmd, stdout=mlog, stderr=subprocess.STDOUT)
        mpath = d / "wifi-air.log"
        for _ in range(40):                     # (each through, or 2 min)
            time.sleep(3)
            mlog.flush()
            if all(any("through the portal" in x for x in n)
                   for n in notes(mpath).values()):
                break
        mlog.flush()
        noted = notes(mpath)
        plog = con.run("cat /tmp/portal.txt", 30) or []
        (out / "portal.txt").write_text("\n".join(plog) + "\n")
        shutil.copy(mpath, out / "wifi-air.log")
        bcns = mpath.read_text().count(f"beacon <{SSID}>")

        leases = {x.split()[2]: x.split()[1] for x in plog
                  if x.startswith("lease ") and len(x.split()) >= 3}
        check(f"the chip beacons <{SSID}> onto the air, and each client "
              "leases an address from Linux (its DHCP answers broadcast: "
              "group frames through the chip" +
              (", under the GTK)" if wpa2 else ")"),
              bcns >= 10 and set(SIMS.values()) <= set(leases) and
              all(any(x.startswith("leased 10.66.0.") for x in n)
                  for n in noted.values()),
              f"beacons={bcns} leases={leases}")
        asked = {x.split()[2] for x in plog
                 if x.startswith("dns ") and len(x.split()) >= 3}
        check("each resolves its OS's check host through the portal's DNS "
              "(Android's, Windows', Apple's)", HOSTS <= asked,
              f"asked={sorted(asked)}")
        moved = [x for x in plog if x.startswith("http ") and
                 x.split()[3] in HOSTS and x.endswith(" 302")]
        check("each one's check is redirected (its TCP against Linux's) and "
              "it finds a captive portal",
              len(moved) >= 3 and
              all(any(x == "behind a captive portal" for x in n)
                  for n in noted.values()),
              f"redirected={len(moved)}")
        signed = {}
        for x in plog:
            w = x.split()
            if x.startswith("signin ") and len(w) >= 3:
                signed[w[2]] = dict(kv.split("=", 1) for kv in w[3:]
                                    if "=" in kv)
        check("each loads the sign-in page and submits its form: the portal "
              "has each one's email and password",
              all(signed.get(m, {}).get("email") == v["email"] and
                  signed[m].get("password") == v["password"]
                  for m, v in LOGIN.items()), f"signins={signed}")
        check("each checks again and is through",
              all(any("through the portal" in x for x in n)
                  for n in noted.values()),
              str({k: v[-1:] for k, v in noted.items()}))
    finally:
        if medium:
            medium.terminate()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
    if not args.keep and d.is_dir() and d.name.startswith("wifiportal-"):
        shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s; logs in {out}")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
