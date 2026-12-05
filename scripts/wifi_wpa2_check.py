#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks WPA2-Personal on the shared Wi-Fi air against Linux's own: the
device as a WPA2 access point (wpa_supplicant's AP mode: its authenticator,
mac80211's CCMP), the medium's client (scripts/wifi_air.py) joining it with
the passphrase. On a running Flipper One.

    scripts/wifi_wpa2_check.py [--keep] [--out DIR]

It starts a device with the shared air (`run --wifi-air`), runs the medium
with one client and no network of its own, told the passphrase
(`--client-psk`), brings up a WPA2-PSK access point on the chip (channel 6,
POMEGRANATE-WPA2), and:
 - the chip beacons it onto the air, WPA2 (its RSN element);
 - the medium's client runs the 4-way handshake with Linux's authenticator:
   messages 1 to 4 on the air, and the station authorized on the AP
   (wpa_cli's [AUTHORIZED]). So Linux took the client's messages 2 and 4
   (their MICs, under the PTK from the passphrase), and the client Linux's
   message 3 (its MIC, its GTK unwrapped with the KEK);
 - the client's data then goes protected (CCMP), and the AP's host takes it
   decrypted: its LLC/SNAP frames (the local experimental ethertype 0x88b5,
   "wifi_air sim-0") on the AP's interface, which only a frame mac80211
   deciphered can reach.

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
from linux_check import Console        # noqa: E402

ROOT = st.ROOT
W = "wlx000ce7464f02"                   # the MT7921's interface
AP_SSID = "POMEGRANATE-WPA2"
AP_PSK = "pomegranate-secret"
SIM0 = "06:4f:4d:00:00:01"              # wifi_air.py's first client

# frames from the AP to the client (0x88b5, "air down"), out of a packet
# socket on the AP's interface: mac80211 hands them to the chip, which
# ciphers them with the client's key on the air
SEND = ("import socket,time\\n"
        "s=socket.socket(socket.AF_PACKET,socket.SOCK_RAW)\\n"
        f"s.bind(('{W}',0))\\n"
        f"src=open('/sys/class/net/{W}/address').read().strip()\\n"
        "h=bytes.fromhex('" + SIM0.replace(":", "") + "')+bytes.fromhex("
        "src.replace(':',''))+bytes([0x88,0xb5])\\n"
        "for i in range(5):\\n"
        " s.send(h+b'air down '+str(i).encode()+bytes(40))\\n"
        " time.sleep(0.3)\\n")
# a count of the 0x88b5 frames on the AP's interface with the client's mark
# in them, for some seconds (a packet socket: what mac80211 delivered)
COUNT = ("import socket,time\\n"
         "s=socket.socket(socket.AF_PACKET,socket.SOCK_RAW,"
         "socket.htons(0x88b5))\\n"
         f"s.bind(('{W}',0))\\n"
         "s.settimeout(0.5)\\n"
         "e,n=time.time()+10,0\\n"
         "while time.time()<e:\\n"
         " try: d=s.recv(2048)\\n"
         " except OSError: continue\\n"
         " n+=b'wifi_air sim-0' in d\\n"
         "print('frames',n)\\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true",
                    help="keep the device afterwards")
    ap.add_argument("--out", help="where any output goes (default: temp)")
    args = ap.parse_args()

    check = st.Checks()
    t0 = time.time()
    name = f"wifiwpa2-{os.getpid()}"
    d = ROOT / "devices" / name
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-wifiwpa2-"))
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
        # the medium: one client that knows the device's network, nothing of
        # the medium's own
        mlog = open(d / "wifi-air.log", "w")
        medium = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "wifi_air.py"), "-n",
             name, "--no-beacon", "--clients", "1", "--beacon-channel", "6",
             "--client-psk", f"{AP_SSID}={AP_PSK}"],
            stdout=mlog, stderr=subprocess.STDOUT)

        con = Console(d / "linux.sock")
        check("Flipper OS reaches its console", con.ready(600))

        # a WPA2-PSK AP on the chip, channel 6 (wpa_supplicant's AP mode: its
        # own authenticator; hostapd is not in the image)
        conf = ('ctrl_interface=/var/run/wpa_supplicant\\n'
                f'network={{\\n ssid="{AP_SSID}"\\n mode=2\\n'
                ' frequency=2437\\n key_mgmt=WPA-PSK\\n proto=RSN\\n'
                f' pairwise=CCMP\\n group=CCMP\\n psk="{AP_PSK}"\\n}}\\n')
        apinfo = con.run(
            f"sudo nmcli dev set {W} managed no 2>/dev/null; "
            f"printf '{conf}' | sudo tee /tmp/ap.conf >/dev/null; "
            f"sudo wpa_supplicant -B -i {W} -c /tmp/ap.conf -f /tmp/wpa.log; "
            f"sleep 2; iw dev {W} info | grep -oE 'type AP'", 60) or []
        time.sleep(3)
        mlog.flush()
        bcns = (d / "wifi-air.log").read_text().count(f"beacon <{AP_SSID}>")
        check(f"the chip is a WPA2 access point and beacons <{AP_SSID}> onto "
              "the air on channel 6",
              apinfo == ["type AP"] and bcns >= 20,
              f"type={apinfo} beacons={bcns}")

        # the medium's client joins it: the 4-way handshake with Linux's
        # authenticator, then authorized (in all_sta the flags line follows
        # the station's MAC)
        flags, authorized = "", False
        for _ in range(15):
            time.sleep(2)
            r = con.run(f"sudo wpa_cli -i {W} all_sta 2>/dev/null", 30) or []
            for i, l in enumerate(r):
                if l.strip() == SIM0 and i + 1 < len(r):
                    flags = r[i + 1]
                    authorized = "AUTHORIZED" in flags
            if authorized:
                break
        mlog.flush()
        log = (d / "wifi-air.log").read_text().splitlines()
        msgs = {m: sum(f"eapol-key M{m}" in l for l in log)
                for m in (1, 2, 3, 4)}
        check("the medium's client runs the 4-way handshake with Linux's "
              "authenticator (messages 1 to 4 on the air) and is authorized "
              "on the AP: Linux took its messages 2 and 4, it Linux's 3",
              authorized and all(msgs.values()),
              f"flags={flags} messages={msgs}")

        # then its data goes protected, and the AP's host takes it decrypted
        con.run(f"printf \"{COUNT}\" > /tmp/count88b5.py", 30)
        got = con.run("sudo python3 /tmp/count88b5.py", 60) or []
        mlog.flush()
        log = (d / "wifi-air.log").read_text().splitlines()
        prot = sum("sim-0" in l and "data (protected)" in l for l in log)
        n = int(got[-1].split()[-1]) if got and got[-1].startswith(
            "frames ") else 0
        check("its data then goes protected (CCMP) and the AP's host takes "
              "it decrypted: its LLC/SNAP frames (0x88b5, 'wifi_air sim-0') "
              "on the AP's interface",
              prot >= 3 and n >= 3, f"protected={prot} delivered={got}")

        # the other way: the AP's frames to the client, ciphered by the chip
        # (the key Linux gave it) and deciphered by the client
        con.run(f"printf \"{SEND}\" > /tmp/send88b5.py; "
                "sudo python3 /tmp/send88b5.py", 60)
        time.sleep(2)
        mlog.flush()
        log = (d / "wifi-air.log").read_text().splitlines()
        down = [l for l in log if "deciphered from its AP: air down" in l]
        check("the AP's own data to it goes protected too, ciphered by the "
              "chip with the key Linux installed (CCMP), and the client "
              "deciphers it", len(down) >= 3, f"deciphered={len(down)}")
    finally:
        if medium:
            medium.terminate()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
    if not args.keep and d.is_dir() and d.name.startswith("wifiwpa2-"):
        import shutil
        shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
