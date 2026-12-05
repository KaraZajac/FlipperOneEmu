#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Flipper OS's side of the launcher's `app` command: FlipCTL's apps in
~/Apps, put there as its App Manager puts them, and opened on the panel.
Sent in over the console and run as the user there; standard library only.

    fo_app.py fetch URL PATH [SHA256 SIZE]   a file into ~/Apps/PATH ("@gw" in
                                             URL: the default route's gateway,
                                             passt's way to this PC's loopback)
    fo_app.py catalogue NAME [URL]           an app of FlipCTL's catalogue by
                                             name, and the runtime it needs; or
                                             of the catalogue at URL ("@gw" as
                                             for fetch), its runtime from there
                                             or else from FlipCTL's
    fo_app.py open PATH                      FlipCTL puts it on the panel
    fo_app.py list                           the apps in ~/Apps

An install is a download beside the file (.part), checked against the
catalogue's SHA-256 and size where there are some, made executable and only
then renamed into place: FlipCTL never sees half a file. A catalogue is an
apps.toml, as FlipCTL's own (flipctl-apps): its [[app]] tables, each with a
name, a path under ~/Apps, a url (one relative to the catalogue's own is
taken from beside it), a sha256 and a size, a runtime it needs or one it
provides.
"""
import hashlib
import os
import pathlib
import socket
import struct
import sys
import tomllib
import urllib.parse
import urllib.request

APPS = pathlib.Path.home() / "Apps"
CATALOGUE = ("https://raw.githubusercontent.com/flipperdevices/flipctl-apps/"
             "dev/apps.toml")
SOCKET = pathlib.Path(os.environ.get("XDG_RUNTIME_DIR",
                                     f"/run/user/{os.getuid()}")) / "flipctl.sock"


def dest(path):
    """where PATH lands: under ~/Apps, or not at all"""
    to = (APPS / path).resolve()
    if APPS.resolve() not in to.parents:
        sys.exit(f"{path}: not a path under ~/Apps")
    return to


def gateway():
    """the default route's gateway (passt's, mapped to this PC's loopback)"""
    with open("/proc/net/route") as f:
        for line in f.readlines()[1:]:
            w = line.split()
            if w[1] == "00000000" and int(w[3], 16) & 2:
                return socket.inet_ntoa(struct.pack("<I", int(w[2], 16)))
    sys.exit("no default route: start the device with --net (passt)")


def fetch(url, path, sha=None, size=None):
    to = dest(path)
    url = url.replace("@gw", gateway())
    to.parent.mkdir(parents=True, exist_ok=True)
    part = to.with_name(to.name + ".part")
    h, n = hashlib.sha256(), 0
    try:
        with urllib.request.urlopen(url, timeout=60) as r, open(part, "wb") as f:
            while chunk := r.read(1 << 16):
                f.write(chunk)
                h.update(chunk)
                n += len(chunk)
    except OSError as e:
        part.unlink(missing_ok=True)
        sys.exit(f"{path}: {e}")
    if (sha and h.hexdigest() != sha) or (size and n != int(size)):
        part.unlink()
        sys.exit(f"{path}: {n} bytes, SHA-256 {h.hexdigest()}; wanted "
                 f"{size} bytes, {sha}")
    part.chmod(0o755)
    part.rename(to)
    print(f"installed: {path} ({n} bytes)")


def load(url):
    """the catalogue at URL: its apps, each url made whole"""
    if "@gw" in url:
        url = url.replace("@gw", gateway())
    try:
        with urllib.request.urlopen(url, timeout=60) as r:
            apps = tomllib.loads(r.read().decode())["app"]
        for a in apps:                  # (one relative to the catalogue's)
            a["url"] = urllib.parse.urljoin(url, a["url"])
    except (OSError, ValueError, KeyError, TypeError) as e:
        sys.exit(f"the catalogue ({url}): {e}")
    return apps


def catalogue(name, url=CATALOGUE):
    apps = load(url)
    app = next((a for a in apps if a["name"].lower() == name.lower()), None)
    if app is None:
        sys.exit(f"{name}: not in the catalogue, which has: " +
                 ", ".join(sorted(a["name"] for a in apps)))
    runtime = app.get("runtime")
    if runtime:                         # (a script: its runtime first)
        rt = next((a for a in apps if a.get("provides") == runtime), None)
        if rt is None and url != CATALOGUE:     # (a catalogue of the app
            rt = next((a for a in load(CATALOGUE)   # alone: FlipCTL's)
                       if a.get("provides") == runtime), None)
        if rt is None:
            sys.exit(f"{name}: no runtime in the catalogue provides {runtime}")
        if not dest(rt["path"]).exists():
            fetch(rt["url"], rt["path"], rt.get("sha256"), rt.get("size"))
    fetch(app["url"], app["path"], app.get("sha256"), app.get("size"))


def open_app(path):
    p = path if path.startswith("/") else str(APPS / path)
    s = socket.socket(socket.AF_UNIX)
    try:
        s.connect(str(SOCKET))
    except OSError as e:
        sys.exit(f"FlipCTL's socket ({SOCKET}): {e}")
    s.sendall(f"open {p}\n".encode())
    s.settimeout(30)
    print(s.recv(4096).decode().strip())


def list_apps():
    for p in sorted(APPS.rglob("*")):
        if p.is_file() and (p.name.endswith(".AppImage") or
                            p.name.endswith(".fap.py")):
            print(p.relative_to(APPS))


def main():
    what = sys.argv[1:] or ["list"]
    if what[0] == "fetch" and len(what) in (3, 5):
        fetch(*what[1:])
    elif what[0] == "catalogue" and len(what) in (2, 3):
        catalogue(*what[1:])
    elif what[0] == "open" and len(what) == 2:
        open_app(what[1])
    elif what[0] == "list":
        list_apps()
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
