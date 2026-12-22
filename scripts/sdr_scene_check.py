#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Checks a scene of one's own for the SDR (`run --sdr-scene`): a carrier and
two recordings replayed at their frequencies, which BirriaSDR's reads on the
device find where and as loud as the scene puts them; the built-in scene's
carriers gone. On a running Flipper One with Flipper OS.

    scripts/sdr_scene_check.py [--keep] [--board f1|f2] [--out DIR]

It writes the scene and its recordings (each a tone: a cs16 one at 10 MSps,
its tone 1 MHz above its middle, and an RTL-SDR's cu8 one at 2.4 MSps, 300
kHz below), starts a device from the Linux check's kept card (run
scripts/linux_check.py once first) with the scene and a network, and reads
with BirriaSDR's release as an app does (scripts/sdr_read.py: FlipCTL's
claim, the burst patch, its reads at fixed gain codes, LNA 1: a level in
dBFS is the emitter's dBm + 22).

Needs passt (the device fetches BirriaSDR's files from this PC) and
scripts/fetch_birriasdr.py's release. Standard library only.
"""
import argparse
import math
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import smoke_test as st                 # noqa: E402  (Checks, LAUNCHER, ROOT)
import linux_check as lc                # noqa: E402  (Console, serve, kept card)
import fetch_birriasdr as birria        # noqa: E402  (BirriaSDR's release)

ROOT = st.ROOT
GAIN = 22                       # dBFS = dBm + the gain (6 dB, LNA 1) + 16
SCENE = """\
# sdr_scene_check.py's scene: MHz, dBm at the antenna
tone 2430 -50                           # a carrier
iq 2445 -60 tone-cs16.iq 10e6           # a recording: its tone 1 MHz up
iq 5790 -56 tone-cu8.iq 2.4e6 cu8       # an RTL-SDR's: 300 kHz down
"""
# (MSps, centre MHz, offsets MHz, the level at each: dBFS, or None: quiet,
# where the built-in scene's carrier was)
READS = [(40, 2437, (-7, 9, -12), (-50 + GAIN, -60 + GAIN, None)),
         (10, 5790, (-0.3,), (-56 + GAIN,))]


def recordings(d):
    """the scene's two recordings, a tone each: 1 MHz at 10 MSps (cs16), a
    tenth of a second, and -300 kHz at 2.4 MSps (cu8), half a second (each a
    whole number of turns: played over and over without a step)"""
    with open(d / "tone-cs16.iq", "wb") as f:
        for k in range(1_000_000):
            w = 2 * math.pi * 1e6 / 10e6 * k
            f.write(struct.pack("<hh", round(8000 * math.cos(w)),
                                round(8000 * math.sin(w))))
    with open(d / "tone-cu8.iq", "wb") as f:
        b = bytearray()
        for k in range(1_200_000):
            w = -2 * math.pi * 300e3 / 2.4e6 * k
            b += bytes((round(127.5 + 100 * math.cos(w)),
                        round(127.5 + 100 * math.sin(w))))
        f.write(b)
    (d / "scene.txt").write_text(SCENE)
    return d / "scene.txt"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true",
                    help="keep the device afterwards")
    ap.add_argument("--board", choices=("f1", "f2"),
                    help="the board (run --board)")
    ap.add_argument("--out", help="where the scene goes (default: temp)")
    args = ap.parse_args()
    if not lc.template_ok():
        sys.exit("no kept card: run scripts/linux_check.py first")
    if not birria.fetched():
        sys.exit("no BirriaSDR release: run scripts/fetch_birriasdr.py")
    if not shutil.which("passt"):
        sys.exit("needs passt (the device fetches BirriaSDR's files)")

    check = st.Checks()
    t0 = time.time()
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-sdrscene-"))
    out.mkdir(parents=True, exist_ok=True)
    scene = recordings(out)
    name = f"sdrscene-{os.getpid()}"
    d = ROOT / "devices" / name
    if d.exists():
        sys.exit(f"{d} is there already")
    d.mkdir(parents=True)
    lc.copy_card(lc.TEMPLATE / "sd.img", d / "sd.img")
    run = [sys.executable, str(st.LAUNCHER), "run", "-n", name, "--detach",
           "--linux", "--net", "--sdr-scene", str(scene), "--kernel-args",
           "systemd.mask=serial-getty@flipserial0.service"]
    if args.board:
        run += ["--board", args.board]
    server = None
    try:
        if subprocess.run(run).returncode:
            sys.exit("the device did not start")
        con = lc.Console(d / "linux.sock")
        check("Flipper OS's console", con.ready(900))
        server = lc.serve({"libbirriasdr.so.0.1.0":
                           birria.DIR / "libbirriasdr.so.0.1.0",
                           "birria_burst": birria.DIR / "birria_burst",
                           "sdr_read.py": ROOT / "scripts" / "sdr_read.py"})
        reads = " ".join(f"--read {r},{c}," + ",".join(f"{o:g}" for o in offs)
                         for r, c, offs, _ in READS)
        got = con.run(
            "for i in $(seq 180); do [ -e /sys/bus/usb/devices/2-1.1:1.3/"
            "driver ] && break; sleep 1; done; "
            "mkdir -p /tmp/sdr && cd /tmp/sdr && G=$(ip route | awk "
            "'/default/{print $3; exit}') && for f in libbirriasdr.so.0.1.0 "
            "birria_burst sdr_read.py; do curl -sS -o $f "
            f"http://$G:{server.server_address[1]}/$f; done; chmod +x "
            "birria_burst; python3 sdr_read.py /tmp/sdr/libbirriasdr.so.0.1.0 "
            f"--burst /tmp/sdr/birria_burst {reads}", 420) or []
        (out / "reads.txt").write_text("\n".join(got) + "\n")
        found = [line.split()[1:] for line in got if line.startswith("read ")]
        check("BirriaSDR's reads on the device, at the scene's frequencies",
              len(found) == len(READS), str(got[-4:]))
        for (rate, centre, offs, want), f in zip(READS, found):
            try:
                levels = [float(x) for x in f[4:]]
            except ValueError:
                levels = []
            ok = len(levels) == len(want) and all(
                (lv < -90) if w is None else abs(lv - w) <= 1.5
                for lv, w in zip(levels, want))
            what = ", ".join(
                f"{centre + o:g} MHz " + ("quiet (the built-in carrier's, "
                                          "gone)" if w is None else
                                          f"at {w} dBFS")
                for o, w in zip(offs, want))
            check(f"... at {rate} MSps around {centre} MHz: {what}", ok,
                  str(f))
    finally:
        if server:
            server.shutdown()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
        if not args.keep and d.name.startswith("sdrscene-"):
            shutil.rmtree(d, ignore_errors=True)
    print(f"{'PASS' if not check.failed else 'FAIL'}: {check.failed} failed, "
          f"{time.time() - t0:.0f} s; the scene in {out}")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
