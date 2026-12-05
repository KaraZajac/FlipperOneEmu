#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""AT commands to the 5G modem's AT port, for Flipper OS's shell: each
command sent, its answer printed (to its OK, ERROR, +CME ERROR or +CMS
ERROR, or an SMS command's "> " prompt), each line on its own.

    sudo python3 modem_at.py [--port /dev/ttyUSB2] COMMAND...

A COMMAND that starts with ">" is what goes after a prompt (+CMGS, +CMGW):
the rest of it, then Ctrl-Z ("\\n" in it a new line). "wait:REGEX:SECONDS"
reads what comes (unsolicited result codes) until a line matches, or the
seconds are up. ModemManager reads the port while it runs, and D-Bus
starts it again if it is only stopped: mask it first (sudo systemctl mask
--runtime --now ModemManager; after, unmask --runtime and start it).
Standard library only.
"""
import argparse
import os
import re
import select
import sys
import termios
import time

FINAL = re.compile(rb"^(OK|ERROR|\+CME ERROR: .*|\+CMS ERROR: .*)$")


class Port:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        a = termios.tcgetattr(self.fd)
        a[0] = a[1] = a[3] = 0                  # raw: no echo, no mapping
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[6][termios.VMIN], a[6][termios.VTIME] = 0, 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        self.buf = b""

    def read(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if r:
            self.buf += os.read(self.fd, 4096)

    def lines(self, until, timeout, prompt=False):
        """lines until @until matches one (or, with @prompt, "> " comes)"""
        out = []
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                line = line.rstrip(b"\r")
                if line:
                    out.append(line)
                    if until.search(line):
                        return out, True
            if prompt and self.buf.lstrip(b"\r\n").startswith(b"> "):
                self.buf = b""
                return out + [b">"], True
            self.read(min(0.2, max(0, end - time.monotonic())))
        return out, False

    def send(self, data):
        os.write(self.fd, data)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", default="/dev/ttyUSB2")
    ap.add_argument("--timeout", type=float, default=30)
    ap.add_argument("command", nargs="+")
    args = ap.parse_args()
    port = Port(args.port)
    status = 0
    for cmd in args.command:
        if cmd.startswith("wait:"):
            _, regex, seconds = cmd.split(":", 2)
            got, ok = port.lines(re.compile(regex.encode()), float(seconds))
        elif cmd.startswith(">"):
            port.send(cmd[1:].replace("\\n", "\r").encode("latin-1") +
                      b"\x1a")
            got, ok = port.lines(FINAL, args.timeout)
        else:
            port.send(cmd.encode("latin-1") + b"\r")
            got, ok = port.lines(FINAL, args.timeout,
                                 prompt=re.match(r"(?i)AT\+CMG[SW]", cmd)
                                 is not None)
        for line in got:
            if line != cmd.encode("latin-1"):   # (its echo, if E1)
                print(line.decode("latin-1"), flush=True)
        if not ok:
            print(f"(no answer to {cmd})", flush=True)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
