#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Fetch MicroPython for a module's RP2350, for `./flipperoneemu run
--module`: its release for the Raspberry Pi Pico 2.

    scripts/fetch_module.py

A module of one's own runs its builder's firmware (docs/MODULES.md); with
none named, --module gives its RP2350 this one, whose prompt on the module's
USB serial port reaches everything the chip has (its pins, ADC, I2C). The
file is pinned by SHA-256 and goes into firmware/module/. Standard library
only.
"""
import hashlib
import pathlib
import sys
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
DIR = ROOT / "firmware" / "module"
NAME = "RPI_PICO2-20260824-v1.29.0.uf2"
SHA256 = "6bfc5d110f293870f60150468dfeec8aec5323b57415a0b9a86e6c334e876e93"
URL = f"https://micropython.org/resources/firmware/{NAME}"
AGENT = {"User-Agent": "fetch/1.0"}


def uf2():
    """the module's firmware, if it is here"""
    path = DIR / f"micropython-{NAME}"
    return path if path.is_file() else None


def main():
    if uf2():
        print(f"fetch_module: already in {DIR.relative_to(ROOT)}")
        return
    print(f"fetch_module: {NAME}")
    with urllib.request.urlopen(urllib.request.Request(URL, headers=AGENT),
                                timeout=120) as r:
        data = r.read()
    if hashlib.sha256(data).hexdigest() != SHA256:
        sys.exit(f"fetch_module: {NAME} is not the release's (SHA-256)")
    DIR.mkdir(parents=True, exist_ok=True)
    (DIR / f"micropython-{NAME}").write_bytes(data)
    print(f"fetch_module: MicroPython for the Pico 2 in "
          f"{DIR.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
