#!/usr/bin/env python3
# /// flipctl
# name = "Modem Status"
# icon = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAA4AAAAOCAYAAAAfSC3RAAAASklEQVR42mNgoBT8BwKS1SALYDMApzyMg64Amwa8GvFpwKoRXQE+g3B6HN2pxAYgVo1ERw/JGv+jAbISA9EascUf0YFCTnIkGgAAYv6vUdk4mU0AAAAASUVORK5CYII="
# status = true
# ///
"""The 5G module's state on the panel: an example of an app against a module.

It reads the modem as any app on the Flipper One would, from ModemManager over its
command line (`mmcli -J`), which needs no privilege. In FlipperOneEmu the modem is
`run --modem`'s, a Quectel RM520N-GL in the M.2 slot, as the 5G module is; on the
device it is the module itself. Nothing here knows which.

It draws with the `flipctl` package that FlipCTL's Python Runtime carries (the
catalogue's "Python Runtime", which `flipperoneemu app install` brings along for a
script). Run reads the modem now, Close leaves; it reads every 2 s on its own.

    ./flipperoneemu run --linux --net --modem
    ./flipperoneemu app install examples/modem-status.fap.py
    ./flipperoneemu app open Dev/modem-status.fap.py
"""

import asyncio
import json

import flipctl


class Modem:
    """What ModemManager says of the first modem it has"""

    def __init__(self):
        self.info = None
        self.error = "Looking for the modem..."
        self.now = False

    async def mmcli(self, *args):
        p = await asyncio.create_subprocess_exec(
            "mmcli", *args, "-J", stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.DEVNULL)
        out, _ = await p.communicate()
        try:
            return json.loads(out) if p.returncode == 0 else None
        except ValueError:
            return None

    async def read(self):
        found = (await self.mmcli("-L") or {}).get("modem-list", [])
        if not found:
            self.info, self.error = None, "No modem: the 5G module is not in"
            return
        m = await self.mmcli("-m", found[0].rsplit("/", 1)[-1]) or {}
        self.info = m.get("modem")
        self.error = None if self.info else "ModemManager does not answer"

    async def run(self, redraw):
        while True:
            await self.read()
            redraw()
            for _ in range(20):                 # (2 s, or Run's now)
                if self.now:
                    break
                await asyncio.sleep(0.1)
            self.now = False

    def rows(self):
        if not self.info:
            return [flipctl.text(self.error)]
        g = self.info.get("generic", {})
        p3 = self.info.get("3gpp", {})
        q = int(g.get("signal-quality", {}).get("value") or 0)
        return [
            flipctl.pair("Model", g.get("model") or "--"),
            flipctl.pair("Operator", p3.get("operator-name") or "--"),
            flipctl.pair("State", g.get("state") or "--"),
            flipctl.pair("Access",
                         ", ".join(g.get("access-technologies") or []) or "--"),
            flipctl.gauge("Signal", f"{q}%", q),
            flipctl.rule(),
            flipctl.pair("Registration", p3.get("registration-state") or "--",
                         dim=True),
            flipctl.pair("Packets", p3.get("packet-service-state") or "--",
                         dim=True),
            flipctl.pair("IMEI", p3.get("imei") or "--", dim=True),
        ]


def main() -> None:
    modem = Modem()
    app = flipctl.Detail(rows=modem.rows,
                         buttons=["Close", "", "", "", "Refresh"],
                         fit_gauges=True)

    @app.on_key
    def _(key):
        if key is flipctl.Key.RUN:
            modem.now = True
            return True
        return False

    app.run(modem.run(app.redraw))


if __name__ == "__main__":
    main()
