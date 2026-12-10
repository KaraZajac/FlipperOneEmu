#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks WPA3-Personal on the shared Wi-Fi air against Linux's own: the
device as a WPA3 access point (wpa_supplicant's AP mode: its SAE, its
authenticator, management frames protected), the medium's client
(scripts/wifi_air.py, scripts/air_sae.py) joining it with the password. On
a running Flipper One.

    scripts/wifi_wpa3_check.py [--keep] [--out DIR]

It starts a device with the shared air (`run --wifi-air`), runs the medium
with one client and no network of its own, told the password as a WPA3
one (`--client-wpa3`), brings up a WPA3 access point on the chip (SAE, PMF
required; channel 6, POMEGRANATE-WPA3), and:
 - the chip beacons it onto the air, WPA3 (its RSN element SAE's);
 - the medium's client runs SAE with Linux's: its commit and confirm, and
   Linux's, on the air (so each took the other's commit, and each proved
   the password to the other: the same password element, by hunting and
   pecking, on both sides), then AKM 8's 4-way handshake (its PTK by
   KDF-SHA256, its MICs AES-CMAC), messages 1 to 4, and is authorized on
   the AP with management frames protected (wpa_cli's [AUTHORIZED][MFP]);
 - its data then goes protected (CCMP) and the AP's host takes it
   decrypted (its LLC/SNAP frames, 0x88b5, on the AP's interface); and the
   AP's own frames to it, ciphered by the chip with the key Linux gave it,
   the client deciphers.
Then the defender's view, the chip a monitor (as FlipCTL's claim makes it)
and the medium's own network in transition mode (WPA2 and WPA3) with three
clients:
 - the monitor tells the network as WPA2 and WPA3 (a downgrade's target)
   and hears each client's SAE;
 - a deauthentication the chip injects at a WPA3 client (unprotected, as an
   attacker's is) leaves it on: its management frames are protected (PMF).

Needs a Flipper OS build (scripts/fetch_os.py). Standard library only.
"""
import argparse
import base64
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import smoke_test as st                 # noqa: E402  (Checks, LAUNCHER, ROOT)
from linux_check import Console, sniffed               # noqa: E402
from wifi_air_check import send_script, sniffing        # noqa: E402
from wifi_wpa2_check import COUNT, SEND                 # noqa: E402

ROOT = st.ROOT
W = "wlx000ce7464f02"                   # the MT7921's interface
AP_SSID = "POMEGRANATE-WPA3"
AP_PASS = "pomegranate-wpa3"
SIM0 = "06:4f:4d:00:00:01"              # wifi_air.py's first client
SIM = [f"06:4f:4d:00:00:0{i + 1}" for i in range(3)]
TEST_BSSID = "02:00:00:50:4f:4d"        # the medium's own network
DEV = "wifiwpa3-"                       # (its devices' names)
# a deauthentication of sim-0, as from the medium's network, unprotected,
# injected through the monitor (radiotap, then the frame)
DEAUTH = ("import socket,struct\n"
          "rt=b'\\x00\\x00\\x08\\x00\\x00\\x00\\x00\\x00'\n"
          "f=struct.pack('<H',0x00c0)+b'\\x00\\x00'+"
          "b'\\x06\\x4f\\x4d\\x00\\x00\\x01'+"
          "b'\\x02\\x00\\x00\\x50\\x4f\\x4d'*2+b'\\x00\\x00'+"
          "struct.pack('<H',7)\n"
          "s=socket.socket(socket.AF_PACKET,socket.SOCK_RAW)\n"
          "s.bind(('mon0',0))\n"
          "[s.send(rt+f) for _ in range(5)]\n"
          "print('SENT')\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true",
                    help="keep the device afterwards")
    ap.add_argument("--out", help="where its logs go (default: temp)")
    args = ap.parse_args()

    check = st.Checks()
    t0 = time.time()
    name = f"{DEV}{os.getpid()}"
    d = ROOT / "devices" / name
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-wifiwpa3-"))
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
        # the medium: one client that knows the device's network as WPA3,
        # nothing of the medium's own
        mlog = open(d / "wifi-air.log", "w")
        medium = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "wifi_air.py"), "-n",
             name, "--no-beacon", "--clients", "1", "--beacon-channel", "6",
             "--client-wpa3", f"{AP_SSID}={AP_PASS}"],
            stdout=mlog, stderr=subprocess.STDOUT)
        mpath = d / "wifi-air.log"

        con = Console(d / "linux.sock")
        check("Flipper OS reaches its console", con.ready(600))

        # a WPA3 AP on the chip, channel 6: wpa_supplicant's AP mode, its SAE
        # and authenticator (hostapd's code), PMF required
        conf = ('ctrl_interface=/var/run/wpa_supplicant\\n'
                f'network={{\\n ssid="{AP_SSID}"\\n mode=2\\n'
                ' frequency=2437\\n key_mgmt=SAE\\n proto=RSN\\n'
                ' pairwise=CCMP\\n group=CCMP\\n ieee80211w=2\\n'
                f' sae_password="{AP_PASS}"\\n psk="{AP_PASS}"\\n}}\\n')
        apinfo = con.run(
            f"sudo nmcli dev set {W} managed no 2>/dev/null; "
            f"printf '{conf}' | sudo tee /tmp/ap.conf >/dev/null; "
            f"sudo wpa_supplicant -B -i {W} -c /tmp/ap.conf -f /tmp/wpa.log; "
            f"sleep 2; iw dev {W} info | grep -oE 'type AP'", 60) or []
        time.sleep(3)
        mlog.flush()
        bcns = mpath.read_text().count(f"beacon <{AP_SSID}> wpa3")
        check(f"the chip is a WPA3 access point and beacons <{AP_SSID}> onto "
              "the air on channel 6, its RSN element SAE's",
              apinfo == ["type AP"] and bcns >= 20,
              f"type={apinfo} beacons={bcns}")

        # the medium's client joins it: SAE, then the 4-way handshake, then
        # authorized (in all_sta the flags line follows the station's MAC)
        flags = ""
        for _ in range(15):
            time.sleep(2)
            r = con.run(f"sudo wpa_cli -i {W} all_sta 2>/dev/null", 30) or []
            for i, x in enumerate(r):
                if x.strip() == SIM0 and i + 1 < len(r):
                    flags = r[i + 1]
            if "AUTHORIZED" in flags:
                break
        mlog.flush()
        log = mpath.read_text().splitlines()
        dev = [x for x in log if x.strip().startswith(name)]
        sim = [x for x in log if x.strip().startswith("sim-0")]
        sae_seen = {
            "its commit": any("auth sae-commit" in x for x in sim),
            "its confirm": any("auth sae-confirm" in x for x in sim),
            "Linux's commit": any("auth sae-commit" in x for x in dev),
            "Linux's confirm": any("auth sae-confirm" in x for x in dev)}
        msgs = {m: sum(f"eapol-key M{m}" in x for x in log)
                for m in (1, 2, 3, 4)}
        check("the medium's client runs SAE with Linux's (each one's commit "
              "and confirm on the air: the same password element, each "
              "proving the password), then AKM 8's 4-way handshake (messages "
              "1 to 4), and is authorized on the AP, its management frames "
              "protected",
              all(sae_seen.values()) and all(msgs.values()) and
              "AUTHORIZED" in flags and "MFP" in flags,
              f"flags={flags} sae={sae_seen} messages={msgs}")

        # then its data goes protected, and the AP's host takes it decrypted
        con.run(f"printf \"{COUNT}\" > /tmp/count88b5.py", 30)
        got = con.run("sudo python3 /tmp/count88b5.py", 60) or []
        mlog.flush()
        log = mpath.read_text().splitlines()
        prot = sum("sim-0" in x and "data (protected)" in x for x in log)
        n = int(got[-1].split()[-1]) if got and got[-1].startswith(
            "frames ") else 0
        check("its data then goes protected (CCMP) and the AP's host takes "
              "it decrypted: its LLC/SNAP frames (0x88b5, 'wifi_air sim-0') "
              "on the AP's interface", prot >= 3 and n >= 3,
              f"protected={prot} delivered={got}")

        # the other way: the AP's frames to the client, ciphered by the chip
        con.run(f"printf \"{SEND}\" > /tmp/send88b5.py; "
                "sudo python3 /tmp/send88b5.py", 60)
        time.sleep(2)
        mlog.flush()
        down = [x for x in mpath.read_text().splitlines()
                if "deciphered from its AP: air down" in x]
        check("the AP's own data to it goes protected too, ciphered by the "
              "chip with the key Linux installed, and the client deciphers "
              "it", len(down) >= 3, f"deciphered={len(down)}")
        shutil.copy(mpath, out / "wifi-air.log")
        (out / "wpa.log").write_text("\n".join(
            con.run("sudo cat /tmp/wpa.log | tail -200", 30) or []) + "\n")

        # the defender's view: the AP down, a monitor on channel 6 (the
        # scan's DROP_OTHER_UC cleared, as FlipCTL's claim does), listening
        # before the medium's transition network and its clients come
        medium.terminate()
        medium.wait()
        dbg = "/sys/kernel/debug/ieee80211/phy0/mt76"
        con.run(f"sudo wpa_cli -i {W} terminate >/dev/null 2>&1; sleep 1; "
                f"sudo ip link set {W} down; sudo iw phy phy0 interface add "
                "mon0 type monitor flags control otherbss; sudo ip link set "
                "mon0 up; sudo iw dev mon0 set channel 6; "
                f"echo $((0x820e5000)) | sudo tee {dbg}/regidx >/dev/null; "
                f"v=$(sudo cat {dbg}/regval); echo $((v & ~0x40000)) | sudo "
                f"tee {dbg}/regval >/dev/null", 60)
        sniff = send_script(con, "wifi_sniff.py")
        con.run(f"(sudo python3 {sniff} mon0 25 > /tmp/wpa3-air.txt 2>&1 &)",
                30)
        sniffing(con, "/tmp/wpa3-air.txt")
        mlog = open(d / "wifi-air2.log", "w")
        m2path = d / "wifi-air2.log"
        medium = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "wifi_air.py"), "-n",
             name, "--beacon-security", "wpa3-transition", "--beacon-psk",
             AP_PASS, "--clients", "3", "--beacon-channel", "6"],
            stdout=mlog, stderr=subprocess.STDOUT)
        time.sleep(10)                          # (all on by now)
        mlog.flush()
        before = m2path.read_text()
        con.run(f"echo {base64.b64encode(DEAUTH.encode()).decode()} | "
                "base64 -d | sudo timeout 10 python3 -", 30)
        time.sleep(6)
        mlog.flush()
        after = m2path.read_text()[len(before):].splitlines()
        rep = []
        for _ in range(15):                     # (its report, at its end)
            rep = con.run("cat /tmp/wpa3-air.txt", 30) or []
            if any(x.startswith("frames ") for x in rep):
                break
            time.sleep(2)
        (out / "wpa3-air.txt").write_text("\n".join(rep) + "\n")
        shutil.copy(m2path, out / "wifi-air2.log")
        air = sniffed(rep)
        saes = {a: air["from"].get((a, "sae"), 0) for a in SIM}
        check("a monitor on the chip tells the medium's network as WPA2 and "
              "WPA3 (transition: a downgrade's target), and hears each "
              "client's SAE (its commit and confirm)",
              air["sec"].get(TEST_BSSID) == "wpa3-transition" and
              all(n >= 2 for n in saes.values()),
              f"sec={air['sec']} sae={saes}")
        check("a deauthentication the chip injects at a WPA3 client "
              "(unprotected, as an attacker's is) leaves it on: its "
              "management frames are protected (PMF)",
              any("deauth" in x and name in x for x in after) and
              any(x.strip().startswith("sim-0 note: an unprotected "
                                       "deauthentication ignored") for x in
                  after) and
              not any(x.strip().startswith("sim-0") and "auth sae-commit" in x
                      for x in after),
              "; ".join(x.strip() for x in after if "sim-0" in x or
                        "deauth" in x)[:300])
    finally:
        if medium:
            medium.terminate()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
    if not args.keep and d.is_dir() and d.name.startswith(DEV):
        shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s; logs in {out}")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
