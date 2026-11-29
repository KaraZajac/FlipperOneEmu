#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Fetch firmware for the LoRa module's RP2350, for `./flipperoneemu run
--lora`: Meshtastic's, for a Raspberry Pi Pico 2 with an SX1262.

    scripts/fetch_lora.py

The module's own firmware is not published. Flipper says the module runs
Meshtastic (and MeshCore and Reticulum); Meshtastic's RP2350 release has a
build for the Pico 2 with Waveshare's SX1262 board (the radio on SPI1: SCK
GP10, MOSI GP11, MISO GP12, CS GP3, BUSY GP2, DIO1 GP20, RESET GP15; DIO2 the
RF switch, a 1.8 V TCXO on DIO3), which the emulated module is wired as.
This downloads that release (pinned by SHA-256) and takes out the Pico 2's
UF2, and the ELF of its debug build beside it (symbols, for
`./flipperoneemu gdb`), into firmware/lora/. Standard library only.
"""
import hashlib
import io
import pathlib
import sys
import urllib.request
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
DIR = ROOT / "firmware" / "lora"
VERSION = "2.7.26.54e0d8d"
BASE = f"https://github.com/meshtastic/firmware/releases/download/v{VERSION}/"
FILES = {           # the release's zip: its SHA-256, the member taken out
    f"firmware-rp2350-{VERSION}.zip":
        ("9b42460eb1abd886bdded30834fd4306d7892ca1cef562f9edf64eab5805976c",
         f"firmware-pico2-{VERSION}.uf2"),
    f"debug-elfs-rp2350-{VERSION}.zip":
        ("5624e70c6ba6e5ac2ba56a1f194afaa4e22b1219394a645d142a00f54e75bd62",
         f"firmware-pico2-{VERSION}.elf"),
}
AGENT = {"User-Agent": "fetch/1.0"}


def uf2():
    """the module's firmware, if it is here"""
    path = DIR / f"meshtastic-pico2-{VERSION}.uf2"
    return path if path.is_file() else None


def main():
    if uf2():
        print(f"fetch_lora: already in {DIR.relative_to(ROOT)}")
        return
    DIR.mkdir(parents=True, exist_ok=True)
    for name, (sha256, member) in FILES.items():
        print(f"fetch_lora: {name}")
        with urllib.request.urlopen(urllib.request.Request(BASE + name,
                                                           headers=AGENT),
                                    timeout=120) as r:
            data = r.read()
        if hashlib.sha256(data).hexdigest() != sha256:
            sys.exit(f"fetch_lora: {name} is not the release's (SHA-256)")
        out = DIR / ("meshtastic-" + member.removeprefix("firmware-"))
        out.write_bytes(zipfile.ZipFile(io.BytesIO(data)).read(member))
    print(f"fetch_lora: Meshtastic {VERSION} for the Pico 2 in "
          f"{DIR.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
