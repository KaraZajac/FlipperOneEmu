#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks the shared Bluetooth LE air: two emulated Flipper Ones on it, red
and blue, and scripts/bt_air.py's scene of advertisers around them. On two
running Flipper Ones.

    scripts/bt_air_check.py [--keep] [--out DIR]

It starts two devices with the Bluetooth air (`run --bt-air`), and the
medium with its scene, and:
 - blue's LE scan (BlueZ's discovery, the HCI events read off a raw socket
   by scripts/bt_sniff.py) hears the scene through the air, each advertiser
   told for what it is from its data: an iPhone (Apple's Nearby Info),
   AirPods (Proximity Pairing), an AirTag (Find My), an iBeacon, Eddystone's
   URL and UID beacons, Fast Pair headphones, a Swift Pair mouse, a
   SmartTag, a Tile, a heart-rate strap; with their data (the iBeacon's
   UUID, major and minor, the URL) and signals;
 - BlueZ's discovery itself lists the discoverable ones (the heart-rate
   strap by its name), not the trackers, which advertise no flags (as on a
   real one);
 - red advertises (btmgmt's instance: the chip's LE Set Advertising Data
   and Enable) and its advertisement goes onto the air with the data its
   host set; blue's scan hears it;
 - a BLE spam (the medium's, as a Flipper Zero's): blue hears its many
   addresses, each kind (Apple's setup pop-ups and AirPods', Fast Pair,
   Swift Pair, Samsung's).

Needs a Flipper OS build (scripts/fetch_os.py). Standard library only.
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
SCENE = {"iphone", "airpods", "airtag", "ibeacon", "eddystone-uid",
         "eddystone-url", "fastpair", "swiftpair", "smarttag", "tile",
         "heartrate"}
SPAM = {"apple-action", "airpods", "fastpair", "swiftpair", "samsung"}
# red's advertisement: its flags; manufacturer data under the test company
# (0xffff), "POMEGRANATE"
RED_ADV = "020106" + "0eff" + "ffff" + b"POMEGRANATE".hex()


def sniffed(lines):
    """scripts/bt_sniff.py's findings"""
    s = {"reports": 0, "adv": {}, "kind": {}, "name": {}, "mfr": {},
         "ibeacon": {}, "url": {}, "addrs": {}}
    for line in lines or []:
        w = line.split(" ")
        try:
            if w[0] == "reports" and len(w) == 2:
                s["reports"] = int(w[1])
            elif w[0] == "adv" and len(w) == 5:
                s["adv"][w[1]] = (w[2], int(w[3]), int(w[4]))
            elif w[0] in ("kind", "name", "url") and len(w) >= 3:
                s[w[0]][w[1]] = " ".join(w[2:])
            elif w[0] == "mfr" and len(w) == 4:
                s["mfr"][w[1]] = (w[2], w[3])
            elif w[0] == "ibeacon" and len(w) == 5:
                s["ibeacon"][w[1]] = (w[2], int(w[3]), int(w[4]))
            elif w[0] == "addrs" and len(w) == 3:
                s["addrs"][w[1]] = int(w[2])
        except ValueError:
            pass
    return s


def start(name):
    d = ROOT / "devices" / name
    if d.exists():
        sys.exit(f"{d} is there already")
    run = [sys.executable, str(st.LAUNCHER), "run", "-n", name, "--detach",
           "--linux", "--bt-air", "--kernel-args",
           "systemd.mask=serial-getty@flipserial0.service"]
    if subprocess.run(run).returncode:
        sys.exit(f"{name} did not start")
    return d


def listen(con, sniff, secs, path):
    """blue's scan for @secs, the HCI events read the while: its report"""
    con.run(f"(sudo python3 {sniff} {secs + 4} > {path} 2>&1 &)", 30)
    time.sleep(1)
    scan = con.run(f"timeout {secs + 20} bluetoothctl --timeout {secs} scan "
                   "on", secs + 40) or []
    rep = []
    for _ in range(15):                         # (it writes it all at its
        rep = con.run(f"cat {path}", 30) or []  # end)
        if any(x.startswith("reports ") for x in rep):
            break
        time.sleep(2)
    return scan, rep


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true",
                    help="keep the devices afterwards")
    ap.add_argument("--out", help="where its logs go (default: temp)")
    args = ap.parse_args()

    check = st.Checks()
    t0 = time.time()
    red, blue = f"btred-{os.getpid()}", f"btblue-{os.getpid()}"
    dr, db = start(red), start(blue)
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-btair-"))
    out.mkdir(parents=True, exist_ok=True)
    medium = None
    mpath = db / "bt-air.log"

    def medium_up(*extra):
        log = open(mpath, "a")
        return subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "bt_air.py"), "-n", red,
             "-n", blue, *extra], stdout=log, stderr=subprocess.STDOUT)

    try:
        cr, cb = Console(dr / "linux.sock"), Console(db / "linux.sock")
        check("both reach Flipper OS's console", cr.ready(600) and
              cb.ready(600))
        powered = all(any("Powered: yes" in x for x in (c.run(
            "for i in $(seq 30); do timeout 10 bluetoothctl show | grep -q "
            "'Powered: yes' && break; sleep 1; done; timeout 10 bluetoothctl "
            "show", 120) or [])) for c in (cr, cb))
        check("... their Bluetooth up (BlueZ's controller powered)", powered)
        sniff = send_script(cb, "bt_sniff.py")

        # the scene, through the air, to blue's scan
        medium = medium_up()
        time.sleep(3)
        scan, rep = listen(cb, sniff, 15, "/tmp/bt-scene.txt")
        (out / "scene.txt").write_text("\n".join(rep) + "\n")
        air = sniffed(rep)
        kinds = set(air["kind"].values())
        check("blue's LE scan hears the scene through the air, each "
              "advertiser told for what it is from its data (an iPhone, "
              "AirPods, an AirTag, an iBeacon, Eddystone URL and UID, Fast "
              "Pair, Swift Pair, a SmartTag, a Tile, a heart-rate strap)",
              SCENE <= kinds, f"missing={sorted(SCENE - kinds)}")
        beacons = list(air["ibeacon"].values())
        sig = {k: air["adv"][a][1] for a, k in air["kind"].items()
               if a in air["adv"]}
        check("... with their data and signals: the iBeacon's UUID, major "
              "and minor, the Eddystone-URL's URL, the strap's name; each "
              "signal near the scene's (the AirPods' -50 dBm, the AirTag's "
              "-74)",
              ("504f4d45-4752-414e-4154-452d42434e31", 1, 2) in beacons and
              "https://example.com" in air["url"].values() and
              "HR_Strap" in air["name"].values() and
              abs(sig.get("airpods", 0) + 50) <= 4 and
              abs(sig.get("airtag", 0) + 74) <= 4,
              f"ibeacon={beacons} url={sorted(set(air['url'].values()))} "
              f"signals={sig}")
        new = [x for x in scan if "[NEW] Device" in x]
        tags = [a for a, k in air["kind"].items()
                if k in ("airtag", "smarttag")]
        check("BlueZ's discovery lists the discoverable ones (the strap by "
              "its name), not the trackers, which advertise no flags (as on "
              "a real one)",
              any("HR Strap" in x for x in new) and tags and
              not any(t in x for t in tags for x in new),
              f"listed={len(new)} trackers={tags}")

        # red advertises: onto the air, as its host set it; blue hears it
        before = mpath.read_text()
        cr.run(f"sudo btmgmt add-adv -d {RED_ADV} 1 >/dev/null 2>&1", 60)
        scan, rep = listen(cb, sniff, 8, "/tmp/bt-red.txt")
        cr.run("sudo btmgmt rm-adv 1 >/dev/null 2>&1", 60)
        (out / "red.txt").write_text("\n".join(rep) + "\n")
        said = [x for x in mpath.read_text()[len(before):].splitlines()
                if f"{red} advertises" in x]
        heard = sniffed(rep)
        reds = [a for a, (co, d) in heard["mfr"].items()
                if co == "ffff" and d == b"POMEGRANATE".hex()]
        check("red advertises (btmgmt's instance: the chip's LE Set "
              "Advertising Data and Enable): its advertisement goes onto the "
              "air with the data its host set, and blue's scan hears it",
              any(x.rstrip().endswith(RED_ADV) for x in said) and
              len(reds) == 1, f"medium={said[:1]} blue={reds}")

        # a BLE spam: blue hears its many addresses
        medium.terminate()
        medium.wait()
        medium = medium_up("--scene", "none", "--spam", "all")
        time.sleep(3)
        scan, rep = listen(cb, sniff, 10, "/tmp/bt-spam.txt")
        (out / "spam.txt").write_text("\n".join(rep) + "\n")
        n = sniffed(rep)["addrs"]
        check("a BLE spam (as a Flipper Zero's): blue hears its many "
              "addresses, a new one each PDU, each kind (Apple's setup "
              "pop-ups and AirPods', Fast Pair, Swift Pair, Samsung's)",
              all(n.get(k, 0) >= 5 for k in SPAM), str(n))
    finally:
        if medium:
            medium.terminate()
        for nm in (red, blue):
            subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n",
                            nm], stdout=subprocess.DEVNULL)
        if mpath.exists():
            shutil.copy(mpath, out / "bt-air.log")
    if not args.keep:
        for d in (dr, db):
            if d.is_dir() and d.name.startswith(("btred-", "btblue-")):
                shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s; logs in {out}")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
