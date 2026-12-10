#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""The Flipper One emulator's window: the device, drawn, live.

    ./flipperoneemu gui [-n NAME]          (or scripts/fo_gui.py)

It shows a Flipper One of this project's own drawing around the emulated
screen, and takes its buttons and touchpad from the mouse and the keyboard:
arrows and Enter the pad, Backspace or Esc Back, F1-F5 the soft keys (Esc,
View, Power, Edit, Run), Tab App Switcher, Space PTT; drag on the touchpad;
the Device menu plugs a charger (Ctrl+U) or a computer (Ctrl+Shift+U) into
the USB-C port. It talks to the device over its front-panel link
(docs/PANEL_LINK.md), and starts the device with the launcher when it is not
running.

FlipperOneEmu is not made by Flipper Devices, and this drawing is not theirs.
"""
import argparse
import os
import pathlib
import subprocess
import sys

from PySide6 import QtCore, QtGui, QtWidgets
from PySide6.QtCore import Qt

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from fo_link import PanelLink                   # noqa: E402
from fo_view import FlipperOneView              # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
LAUNCHER = ROOT / "flipperoneemu"
# what the USB PD charger may offer (the panel link's `pd`), as it says it
PD_OFFERS = (
    ("5V3A 9V3A 15V3A 20V3A PPS3.3-11V3A PPS3.3-21V3A",
     "&60 W, PPS up to 21 V (as it starts)"),
    ("5V3A 9V2.77A PPS3.3-5.9V3A PPS3.3-11V2.25A",
     "&25 W phone charger, PPS up to 11 V"),
    ("5V3A 9V3A 15V3A 20V2.25A", "&45 W, fixed supplies only"),
    ("5V3A 9V2.22A", "&20 W, 5 and 9 V"),
    ("5V3A", "5 V &only"),
)


class MainWindow(QtWidgets.QMainWindow):
    def __init__(self, name, zoom=2, start=True, linux=False, uboot=False,
                 cpus=None, net=False, wifi=False):
        super().__init__()
        self.name = name
        self.linux = linux or uboot     # Flipper OS on the RK3576 too
        self.uboot = uboot              # ... through U-Boot's boot menu
        self.cpus = cpus                # ... on that many of its cores
        self.net = net                  # ... its Ethernet on this PC's network
        self.wifi = wifi                # ... an access point near it
        self.dir = ROOT / "devices" / name
        self.state = "connecting"
        self.setWindowTitle(f"{name}: Flipper One (FlipperOneEmu)")
        self.view = FlipperOneView(name, zoom)
        holder = QtWidgets.QWidget()
        lay = QtWidgets.QHBoxLayout(holder)
        lay.setContentsMargins(12, 12, 12, 12)
        lay.addWidget(self.view, 0, Qt.AlignCenter)
        self.setCentralWidget(holder)
        self.status = QtWidgets.QLabel()
        self.statusBar().addWidget(self.status, 1)

        self.link = PanelLink(self.dir / "panel.sock", parent=self)
        self.link.hello.connect(self._hello)
        self.link.lost.connect(self._lost)
        self.link.busy.connect(lambda: self._say("busy: another program has "
                                                 "the panel"))
        self.link.rows.connect(self.view.set_rows)
        self.link.lcd.connect(self._lcd)
        self.link.backlight.connect(self.view.set_backlight)
        self.link.leds.connect(self.view.set_leds)
        self.link.haptic.connect(self.view.set_haptic)
        self.link.usb.connect(self._usb)
        self.link.pd.connect(self._pd)
        self.link.headset.connect(self._headset)
        self.link.hdmi.connect(self._hdmi)
        self.link.stopped.connect(self._stopped)
        self.link.power.connect(self._power)
        self.link.ambient.connect(self._ambient)
        self.view.key.connect(self._key)
        self.view.touch.connect(self._touch)
        self.lcd_on = False
        self.powered = True
        self.usb = 0
        self.pd_contract = ""
        self.headset = "0"

        self._menus()
        self._lost()
        self.link.start()
        if start and not (self.dir / "panel.sock").exists():
            self.start()

    def _menus(self):
        device = self.menuBar().addMenu("&Device")
        self._action(device, "&Start", self.start)
        self._action(device, "S&top", self.stop)
        self._action(device, "&Restart", self.restart)
        device.addSeparator()
        port = device.addMenu("The &USB-C port")
        group = QtGui.QActionGroup(self)
        self.usb_actions = []
        for what, (text, key) in enumerate((("&Nothing in it", None),
                                            ("A &charger", "Ctrl+U"),
                                            ("A c&omputer", "Ctrl+Shift+U"),
                                            ("A USB &PD charger",
                                             "Ctrl+Alt+U"))):
            a = self._action(port, text, lambda _=False, w=what: self._plug(w),
                             key)
            a.setCheckable(True)
            a.setChecked(what == 0)
            group.addAction(a)
            self.usb_actions.append(a)
        offers = port.addMenu("What the PD charger &offers")
        group = QtGui.QActionGroup(self)
        self.offer_actions = {}
        for offer, text in PD_OFFERS:
            a = self._action(offers, text, lambda _=False, o=offer:
                             self.link.set_pd_offer(o))
            a.setCheckable(True)
            group.addAction(a)
            self.offer_actions[offer] = a
        jack = device.addMenu("The &headphone jack")
        group = QtGui.QActionGroup(self)
        self.jack_actions = []
        for what, text in (("0", "&Nothing in it"), ("1", "A &headset")):
            a = self._action(jack, text, lambda _=False, w=what:
                             self.link.set_headset(w))
            a.setCheckable(True)
            a.setChecked(what == "0")
            group.addAction(a)
            self.jack_actions.append(a)
        jack.addSeparator()
        self.button_actions = []
        for what, text in (("play", "Its &play button"),
                           ("volup", "Its volume &up"),
                           ("voldown", "Its volume &down"),
                           ("assist", "Its &assistant button")):
            a = self._action(jack, text, lambda _=False, w=what:
                             self._headset_button(w))
            a.setEnabled(False)
            self.button_actions.append(a)
        hdmi = device.addMenu("The H&DMI port")
        group = QtGui.QActionGroup(self)
        self.hdmi_actions = []
        for on, text in ((False, "&Nothing in it"), (True, "A &monitor")):
            a = self._action(hdmi, text, lambda _=False, on=on:
                             self.link.set_hdmi(on))
            a.setCheckable(True)
            a.setChecked(not on)
            group.addAction(a)
            self.hdmi_actions.append(a)
        hdmi.addSeparator()
        hdmi.addAction("Its picture: shot --hdmi, or run --vnc").setEnabled(
            False)
        air = device.addMenu("The &temperature around it")
        group = QtGui.QActionGroup(self)
        self.ambient_actions = {}
        for c, text in ((0, "&0 °C"), (25, "&25 °C, a room's"), (40, "&40 °C"),
                        (60, "&60 °C"), (85, "&85 °C: Linux slows its cores"),
                        (110, "&110 °C: too hot to run")):
            a = self._action(air, text, lambda _=False, c=c:
                             self.link.set_ambient(c))
            a.setCheckable(True)
            a.setChecked(c == 25)
            group.addAction(a)
            self.ambient_actions[c] = a
        self.ambient_group = group
        device.addSeparator()
        self._action(device, "Save the &screen as a picture…", self.save_screen,
                     "Ctrl+S")
        device.addSeparator()
        self._action(device, "&Quit", self.close, "Ctrl+Q")
        view = self.menuBar().addMenu("&View")
        group = QtGui.QActionGroup(self)
        for z in (1, 2, 3):
            a = self._action(view, f"Zoom {z}×", lambda z=z: self.view.set_zoom(z),
                             f"Ctrl+{z}")
            a.setCheckable(True)
            a.setChecked(z == self.view.zoom)
            group.addAction(a)
        help_ = self.menuBar().addMenu("&Help")
        self._action(help_, "Keys and buttons", self._keys_help)
        self._action(help_, "About FlipperOneEmu", self._about)

    def _action(self, menu, text, slot, shortcut=None):
        a = menu.addAction(text)
        a.triggered.connect(slot)
        if shortcut:
            a.setShortcut(shortcut)
        return a

    # ---- the device, through the launcher

    def _launch(self, *args):
        return subprocess.run([sys.executable, str(LAUNCHER), *args, "-n",
                               self.name], capture_output=True, text=True,
                              stdin=subprocess.DEVNULL)

    def start(self):
        r = self._launch("run", "--detach",
                         *(["--linux"] if self.linux else []),
                         *(["--uboot"] if self.uboot else []),
                         *(["--cpus", str(self.cpus)] if self.cpus else []),
                         *(["--net"] if self.net else []),
                         *(["--wifi"] if self.wifi else []))
        if r.returncode:
            self._say((r.stderr or r.stdout).strip().splitlines()[-1]
                      if (r.stderr or r.stdout).strip() else "could not start")
        else:
            self._say("starting")

    def stop(self):
        self._launch("stop")

    def restart(self):
        self.stop()
        QtCore.QTimer.singleShot(600, self.start)

    # ---- what the link says

    def _say(self, text):
        self.status.setText(text)

    def _hello(self):
        self.state = "running"
        self._say(self._running())
        self._hint()

    def _running(self):
        if not self.powered:
            return ("off (the charger's ship mode, or its shutdown): plug "
                    "in a charger, Ctrl+U, to turn it on")
        return "running" + ("", " · a charger in its USB-C port",
                            " · a computer on its USB-C port",
                            " · a USB PD charger in its USB-C port" +
                            self.pd_contract)[self.usb]

    def _power(self, on):
        self.powered = on
        if self.state == "running":
            self._say(self._running())
        self._hint()

    def _plug(self, what):
        self.link.set_usb(what)
        self.usb_actions[self.usb].setChecked(True)     # until it says so

    def _headset(self, what):
        self.headset = what
        self.jack_actions[0 if what == "0" else 1].setChecked(True)
        for a in self.button_actions:
            a.setEnabled(what != "0")

    def _hdmi(self, on):
        self.hdmi_actions[1 if on else 0].setChecked(True)

    def _headset_button(self, what):
        """a press of the headset's button: held a moment, let go"""
        if self.headset != "0":
            self.link.set_headset(what)
            QtCore.QTimer.singleShot(300, lambda: self.link.set_headset("1"))

    def _ambient(self, celsius):
        a = self.ambient_actions.get(round(celsius))
        if a and abs(celsius - round(celsius)) < 0.05:
            a.setChecked(True)
        else:                           # (a program set another)
            self.ambient_group.setExclusive(False)
            for a in self.ambient_actions.values():
                a.setChecked(False)
            self.ambient_group.setExclusive(True)

    def _usb(self, what):
        self.usb = what if 0 <= what <= 3 else 0
        self.usb_actions[self.usb].setChecked(True)
        if self.state == "running":
            self._say(self._running())

    def _pd(self, kind, what):
        if kind == "offer":
            for offer, a in self.offer_actions.items():
                a.setChecked(offer == what)
        elif kind == "contract":
            k, mv, ma = (what.split() + ["", "0", "0"])[:3]
            v, a = int(mv) / 1000, int(ma) / 1000
            self.pd_contract = (f": {v:g} V, {a:g} A" + {
                "fixed": "", "pps": " (PPS)"}.get(k, " (no contract)")
                if int(mv) else ": off (a hard reset)")
            if self.state == "running":
                self._say(self._running())

    def _lost(self):
        self.state = "off"
        self.view.release_all()
        self.view.set_lcd(False)
        self.view.set_haptic(False)
        self._say("not running: Device > Start")
        self._hint()

    def _lcd(self, on):
        self.lcd_on = on
        self.view.set_lcd(on)
        self._hint()

    def _stopped(self, why):
        if why:
            self._say(f"stands still ({why})")
        elif self.state == "running":
            self._say(self._running())

    def _hint(self):
        if self.state != "running":
            self.view.set_hint("not running")
        elif not self.powered:
            self.view.set_hint("off", "(plug in a charger:", "Ctrl+U)")
        elif not self.lcd_on:
            self.view.set_hint("the screen is off", "(the firmware has not",
                               "switched it on)")
        else:
            self.view.set_hint()

    def _key(self, name, down):
        (self.link.press if down else self.link.release)(name)

    def _touch(self, x, y, down):
        if down:
            self.link.touch(x, y)
        else:
            self.link.touch_end()

    # ---- the rest

    def save_screen(self):
        path, _ = QtWidgets.QFileDialog.getSaveFileName(
            self, "Save the screen", str(pathlib.Path.home() / "screen.png"),
            "PNG pictures (*.png)")
        if path:
            self.view.screen_image().scaled(
                256 * 4, 144 * 4, Qt.IgnoreAspectRatio,
                Qt.FastTransformation).save(path)

    def _keys_help(self):
        QtWidgets.QMessageBox.information(self, "Keys and buttons", (
            "Arrows: the pad · Enter: OK · Backspace or Esc: Back\n"
            "F1 Esc · F2 View · F3 Power · F4 Edit · F5 Run (the soft keys)\n"
            "Tab: App Switcher · Space: PTT\n"
            "Click the buttons; drag on the touchpad.\n"
            "Ctrl+U: a charger in the USB-C port; Ctrl+Shift+U: a computer;\n"
            "Ctrl+Alt+U: a USB PD charger (Device > The USB-C port: nothing\n"
            "in it, and what the PD charger offers)."))

    def _about(self):
        QtWidgets.QMessageBox.about(self, "About FlipperOneEmu", (
            "<p><b>FlipperOneEmu</b>: the Flipper One in QEMU, its MCU first."
            "</p><p>This window draws a Flipper One of its own around the "
            "emulator's screen; it is not Flipper Devices' artwork, and "
            "FlipperOneEmu is not made by Flipper Devices.</p>"
            "<p>BSD-3-Clause. github.com/KaraZajac/FlipperOneEmu</p>"))

    def closeEvent(self, e):
        self.view.release_all()
        self.link.close()
        super().closeEvent(e)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-n", "--name", default="one", help="the device's name")
    ap.add_argument("--zoom", type=int, default=2)
    ap.add_argument("--linux", action="store_true",
                    help="start Flipper OS on the RK3576 too (the device's "
                         "microSD card; scripts/fetch_os.py first)")
    ap.add_argument("--uboot", action="store_true",
                    help="... through U-Boot, as on the device: its boot menu "
                         "on the screen, the pad to pick an entry")
    ap.add_argument("--cpus", type=int, metavar="N",
                    help="... Linux on N of its eight cores (4: quicker here)")
    ap.add_argument("--net", action="store_true",
                    help="... its first Ethernet port on this PC's network "
                         "(passt)")
    ap.add_argument("--wifi", action="store_true",
                    help="... and an access point near it, on this PC's "
                         "network (passt): an open and a WPA2 network")
    ap.add_argument("--no-start", action="store_true",
                    help="do not start the device; wait for it")
    ap.add_argument("--shot", metavar="FILE.png",
                    help="save the window as a picture after --after seconds, "
                         "and quit (for tests; runs off-screen too)")
    ap.add_argument("--after", type=float, default=3.0)
    args = ap.parse_args()
    app = QtWidgets.QApplication(sys.argv[:1])
    app.setApplicationName("FlipperOneEmu")
    w = MainWindow(args.name, args.zoom, start=not args.no_start,
                   linux=args.linux, uboot=args.uboot, cpus=args.cpus,
                   net=args.net, wifi=args.wifi)
    w.show()
    if args.shot:
        def shoot():
            w.grab().save(args.shot)
            app.quit()
        QtCore.QTimer.singleShot(int(args.after * 1000), shoot)
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
