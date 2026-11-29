#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Fetch BirriaSDR's Flipper One release: the library that SDR apps use on the
Wi-Fi chip (FlipCTL's FPV Receiver bundles it), for scripts/linux_check.py.

    scripts/fetch_birriasdr.py

Downloads the arm64 tarball of flipperdevices/BirriaSDR's release
v0.1.0-flipperone.3, checks it against the SHA-256 that the FPV Receiver
pins it by, and takes libbirriasdr.so.0.1.0 and birria_burst out of it into
firmware/birriasdr/. The check sends them into the device through passt (its
gateway is this PC's loopback), so it runs without the internet afterwards.
Standard library only.
"""
import hashlib
import io
import pathlib
import sys
import tarfile
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
DIR = ROOT / "firmware" / "birriasdr"
URL = ("https://github.com/flipperdevices/BirriaSDR/releases/download/"
       "v0.1.0-flipperone.3/flipperone-wifi-sdr-arm64.tar.gz")
SHA256 = "460a6107db3ff3f741e7c3045311babeb86460bbddf8a61ddd5a2cd5ce86680c"
MEMBERS = {"usr/local/lib/libbirriasdr.so.0.1.0": "libbirriasdr.so.0.1.0",
           "usr/local/bin/birria_burst": "birria_burst"}
AGENT = {"User-Agent": "fetch/1.0"}


def fetched():
    """the files, if they are there"""
    files = [DIR / name for name in MEMBERS.values()]
    return files if all(f.is_file() for f in files) else None


def main():
    if fetched():
        print(f"fetch_birriasdr: already in {DIR.relative_to(ROOT)}")
        return
    with urllib.request.urlopen(urllib.request.Request(URL, headers=AGENT),
                                timeout=60) as r:
        data = r.read()
    if hashlib.sha256(data).hexdigest() != SHA256:
        sys.exit("fetch_birriasdr: the tarball is not the release's (SHA-256)")
    DIR.mkdir(parents=True, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tar:
        for member in tar.getmembers():
            name = member.name.split("/", 1)[-1]
            if name in MEMBERS and member.isfile():
                out = DIR / MEMBERS[name]
                out.write_bytes(tar.extractfile(member).read())
                out.chmod(0o755)
    if not fetched():
        sys.exit("fetch_birriasdr: the tarball lacks what it should have")
    print(f"fetch_birriasdr: {', '.join(MEMBERS.values())} in "
          f"{DIR.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
