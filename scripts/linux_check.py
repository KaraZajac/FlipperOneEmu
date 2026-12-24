#!/usr/bin/env python3
# Copyright (c) 2026, Kara Zajac
# SPDX-License-Identifier: BSD-3-Clause
"""Headless check of the whole device: does Flipper OS run beside the MCU?

    scripts/linux_check.py [--keep] [--fresh] [--uboot | --mcu-update | --lora] [--out DIR]
    scripts/linux_check.py --maskrom [--loader LOADER.bin] [--keep] [--out DIR]

Boots a throwaway device with Flipper OS on its RK3576, devices/linux-PID
(removed at the end unless --keep), and checks it through its sockets:

- the RK3576 starts when the MCU firmware switches its rail on, and the
  front-panel link says so; the kernel boots on the Flipper One's device
  tree; the MCU sees its driver (CPU state 2) and then user space (3);
- Flipper OS reaches its login on the console; FlipCTL draws on the
  Flipper's screen (its frames over the display SPI, through the MCU), and
  a key pressed on the panel reaches it, through the MCU and the I2C link;
- Linux reads the main board's chips over the bus it shares with the MCU:
  the INA219 on VSYS, the five INA4230s; as a real one reads (the sbc-bench
  run of a rev. F0B0C1): its cores' revisions (the A72s r1p0), its OTP's
  first bytes, the PMIC's rails as they come up, the NPU's off, and the
  power monitors on them (the NPU's rail at 0 V, a shunt the other way
  round reading negative, the big cores' rail at their regulator's
  voltage); its root is the microSD card, a UHS-I card at SDR104 and 1.8 V
  as a real one's runs (its I/O rail at 1.8 V on its monitor); its
  UFS comes as its maker ships it (`run --ufs-factory`: one LU, its boot
  feature off) and is provisioned as the Flipper OS installer does it
  (scripts/ufs_provision.py: the installer's configuration descriptor
  written, fDeviceInit, a rescan), to its scheme (its LUs, boot LUs A and B,
  bBootLunEn); an NVMe in the M.2 slot (PCIe0, `run --nvme`)
  is a 256 GB one, and 4 MiB written to it read back the same; a monitor
  in the HDMI port (`run --hdmi`) lights at 1280x720 with the console on
  it, the Flipper's screen still fb0, its picture not black, a 10-bit
  framebuffer (AR30, as a compositor's) shown as drawn, and Linux sees it
  pulled out and plugged in again; USB0 is in
  its device role with its Type-C port, USB1's root hubs are there, and the
  battery reads (its chain waits on USB0's role switch); a USB PD charger in
  the USB-C port (the panel's `usb 3`) gets TCPM's contract for its most
  power, and (2517 on) FlipCTL's charging policy moves to its PPS supply and
  steers the voltage, the battery taking its whole charge current (and at
  42.5 °C its thermal zone's), and caps a charger of fixed supplies alone
  through the port's capability sets; the charger's ADC
  (Flipper OS 2516 on: VBUS, IBUS, VSYS, its die, the battery's thermistor
  at the gauge's temperature), with a charger plugged in its 3 A drawn and
  held to, and its health cool, warm, hot, cold and good as the panel's
  ambient takes the battery through its ranges, the charge slowed or
  stopped as they have it, and (2517 on) the charger a cooling device of
  the battery's thermal zone, a tenth of its charge current off for each of
  the zone's trips reached from 40 °C; the MT7921's
  Bluetooth is on USB1 with its firmware loaded, behind the board's hub (its
  USB 2.0 and SuperSpeed hubs, the device tree's nodes) at SuperSpeed, hci0,
  BlueZ's controller
  powered, a scan finds the LE beacon and sensor near it and the BR/EDR
  speaker, nothing else, BlueZ connects to the sensor (its GATT services, its
  battery) and pairs with the speaker (SSP, its SDP), and PipeWire plays a
  tone to it (A2DP, SBC: `run --speaker`'s file has it) and sets its volume
  (AVRCP's absolute volume, the speaker's own); its Wi-Fi is
  mt7921u's with its
  firmware running, wlx000ce7464f02, NetworkManager's, and a scan completes
  and finds nothing, or with passt (`run --wifi`) the access point near it,
  whose open network NetworkManager joins (an address by DHCP, a gateway that
  answers, its data at 802.11n's MCS 15), then its WPA2 one (the 4-way
  handshake), its 5 GHz one (802.11ax: 80 MHz, HE-MCS 11 both ways) and
  its WPA3 one (SAE, management frames protected; a wrong passphrase
  refused); in monitor mode, as FlipCTL's wifi-monitor claim makes it for
  the Wi-Fi Scanner app, it hears the networks' beacons, and once the RX
  filter lets other stations' unicast in (through mt76's debugfs, as the
  claim does) their clients at their work, each at its signal and rate and
  named by its WPS (scripts/wifi_sniff.py reads them as the app does); on
  5 GHz the same at HE rates, the channel's survey busy; lent to an SDR app
  (FlipCTL's mt7921 claim, as its FPV Receiver borrows it) the chip is
  BirriaSDR's receiver: birria_burst's patch (0x84 at burst 3, the chip
  enumerated again), libbirriasdr booting its program by the chip's ROM and
  reading at 10, 40 and 80 MSps (the scene's carriers at their levels), a
  recovering read cancelled, then the chip the Wi-Fi's again
  (scripts/sdr_read.py, BirriaSDR's release fetched once by
  scripts/fetch_birriasdr.py);
  with its rfkill blocked the chip leaves USB, unblocked it comes back cold;
  each Ethernet port
  has its RTL8211F, and with passt installed port 1 is on this PC's network
  (`run --net`): a link, an address by DHCP, a gateway that answers; port 2
  has a cable to a LAN of its own (`run --lan`), where scripts/lan_host.py
  is the DHCP server and gateway: a link, an address from it, its ping
  answered, and the Flipper's to it;
  the CPU clusters' clocks come from TF-A's SCMI server, and cpufreq has
  both clusters; the cores idle with WFI (the machine drops the tree's
  power-down idle state); the six thermal zones read the TSADC, with the trims the
  OTP holds; the SARADC reads the boot strap's divider, the MCU's BOOT1
  (and follows it as the MCU's `saradc set_id` changes it) and the board's
  revision;
- a computer plugged into the USB-C port (the panel's `usb 2`) reaches
  USB0, and enumerates Flipper OS's gadget (NCM, MTP, a serial port), which
  Linux sees configured at high speed; a line goes each way over its
  serial port (ttyGS0, the host's chardev at the other end); unplugged,
  Linux sees the computer go;
- Flipper OS's sound card (the NAU8822 codec on SAI2) plays a tone of 2 s
  at 1 kHz, and the codec gives it out: the device's audio.wav, from QEMU's
  wav backend (`run --audio`), has 2 s of 1 kHz; so do the HDMI monitor's
  speakers, by their card on SAI6 and (build 2531 on) by PipeWire's output
  for them, which goes and comes with the monitor; its internal microphone
  hears the device's mic.wav (`run --mic`), 440 Hz, and arecord gets that
  at its level, as does PipeWire's own source for it (build 2529 on); so
  does a headset's, plugged in on the panel link (and pulled out: silence),
  which Linux sees go in, with its mic and its volume up button, by the
  codec's microphone bias (build 2529 on);
- its clock keeps the host's time (the generic timer at 24 MHz exactly);
- the UART between the chips: what Linux sends on ttyS1 (UART4) reaches
  the MCU's UART0 and comes back from its uart_echo, and linux4.sock sees
  it go;
- `systemctl reboot` starts the RK3576 again, and the kernel with it;
  `systemctl poweroff` switches it off (PSCI), after which the MCU cuts
  its rail; the MCU's CPU app switches it on again, and the kernel starts;
- no oops, panic or RCU stall in the kernel's log, and no crash in the
  MCU's.

The getty on the USB gadget's serial port is masked on the kernel's command
line (systemd.mask=), for Flipper OS's OS-02 (docs/FIRMWARE_BUGS.md): with
no computer on the gadget it can keep the console's getty from starting
(and the check uses that serial port itself).

With --uboot it checks the boot through U-Boot instead, as on the device
(`run --uboot`), from the kept card. First U-Boot stops at its shell (`s`
at power-on), and its rockusb makes USB0 a Rockusb device, which the
computer enumerates; in Rockusb's Loader mode over USB/IP (fo_rockusb.py)
sectors read are the card's, and 64 KiB written read back the same and are
in the card's image (then put back); the boot command goes on (the
image's, but for its going round again when the menu fails). Then: the machine loads
U-Boot from the card's u-boot.itb as SPL would, and U-Boot sees the board's
revision and the 4 GiB of DRAM the DDR blob left word of (or the
--memory model's: 8, or 16 and a 128 GB UFS); it finds the
card's boot entries and shows its boot menu on the Flipper's screen; the
Flipper's keys pick the Basic profile (Minimal before build 2519) of the
build's kernel (a U-Boot built without its menu, Flipper OS's OS-12, has it
picked from its shell instead), and U-Boot boots it with the entry's own options, a seed for KASLR (from the TRNG) and
all of the DRAM past TF-A's 2 MiB; Flipper OS reaches its login. A 5G modem
is in the M.2 slot (`run --modem`; the default check has an NVMe there): a
Quectel RM520N-GL on USB 3 (the hub's port 4) once Linux's tree powers the
slot, its five interfaces as the module's (DIAG, NMEA and two AT ports on
option, QMI on qmi_wwan), ModemManager registering it on its network, its
GNSS started as on the device (gps-unmanaged) and a fix read off ttyUSB1,
and with passt a call on it, NetworkManager's, the gateway answering
through it. A reboot
comes back to U-Boot's menu (or its shell, OS-12), and from there to the
kernel and the login again; and a reboot with --reboot-argument=maskrom (the tree's reboot mode)
leaves the RK3576 in its MaskROM, which the computer enumerates. A computer
is on the USB-C port from the start: the boot entry's options mask no getty
(OS-02).

With --mcu-update it checks the MCU's firmware updated from Flipper OS, as
the device's own update does it (needs passt): the MCU's updater answers over
I2C (its version, slot A, a normal boot); Flipper OS fetches the MCU's own
image over port 1's network (from this PC's loopback) and writes it to the
firmware class, which sends it to the MCU over I2C to be staged in slot B; at
a reboot the MCU boots it (the boot ROM's flash-update boot), buys it (its
try-before-you-buy), and powers Flipper OS again, which reads slot B and a
flash-update boot.

With --lora it checks the LoRa module on the GPIO header instead (`run --lora`,
from the kept card; needs passt and scripts/fetch_lora.py's firmware): its RP2350,
running Meshtastic's firmware for the Pico 2, enumerates on the board's hub (1-1.1,
2e8a:000f) and cdc_acm makes it ttyACM0; Meshtastic's serial API answers
scripts/lora_mesh.py (sent in over port 1's network) with a new node's state, no
region; `region EU_868` makes the module reboot, the chip alone (its USB gone and
back, Linux up all along), and come back on EU_868's LongFast, its node the same;
then a text to the channel goes out of its SX1262 at 869.525 MHz (SF11, 250 kHz) to
the air (scripts/lora_air.py), whose mesh's repeater floods it (the module's
implicit ack) and whose bot answers, and the answer reaches Flipper OS; and a text to
the bot alone, which Meshtastic sends with PKI only (X25519, AES-256-CCM: the nodes'
keys from their node info), gets the bot's ack, and its answer.

With --module it checks a module of one's own there instead (`run --module
examples/module-hub.json`, from the kept card; needs passt and
scripts/fetch_module.py's MicroPython): a USB hub at 1-1.1, and behind it an RP2350
with MicroPython, whose prompt has its pins, its ADC and the power monitor on its
I2C; a u-blox receiver; and a HackRF Pro and a Proxmark 5 that come to USB when the
RP2350 switches their supplies on, and go when it is reset. scripts/module_usb.py
(sent in over port 1's network) talks to each, then to all of them at once: the
HackRF at 10 MSps, the Proxmark's own speed test, 25 GNSS solutions a second.

With --maskrom it checks the RK3576's boot ROM in its USB download instead,
on a blank device (`run --uboot`, `--usbip`): the boot ROM finds nothing to
boot on the UFS's boot LU or the card, and waits in its MaskROM; a computer
plugged in enumerates it (2207:350e) and fo_rockusb.py lists it, a Rockusb
device; over USB/IP, 0x471 code with a wrong CRC is dropped, and with its CRC
runs (the machine's DDR blob); with --loader, the loader's download-boot (the
Flipper OS installer's installer-falcon-loader.bin: SPL in Falcon mode, the
machine's, starts the installer's kernel, and its interface comes to the
Flipper's screen), else 0x472 code with no FIT in it, a usbplug, which the
machine plays: the device comes back in Rockusb's Loader mode (bcdUSB 2.01);
its chip-info, flash-info, capability and storage (the UFS's LU 0); 64 KiB
written far out on the UFS read back the same and are in its image, then
erased; the same on the card, after a switch of storage; a read past the
end fails; fo_rockusb.py's write-bmap writes an image's mapped ranges onto
the card, and leaves its other blocks. With a kept card
(build/linux-check/sd.img), its first 12 MiB (Flipper OS's U-Boot) written
to the blank card through it: a reset into the MaskROM (rkdeveloptool's rd
3) stays there, the card notwithstanding; the usbplug again, and its reset
boots U-Boot from the card. (Without one, its reset finds nothing to boot,
and the boot ROM waits in its MaskROM.) Then Stop, and the MCU's Maskrom
(MASKROM_EN) puts it in its USB download again.

A first boot takes several minutes (Flipper OS sets itself up); the first
run keeps its card as build/linux-check/sd.img, as it is after the checked
power-off, and later runs start from a copy of it (a reflink where the
filesystem has them), for the same Flipper OS build. --fresh does a first
boot anyway, and keeps that card instead. On a slow PC (busy, or its clock
down) the waits after the first login stretch as much as that boot did
over 200 s (400 s for a first boot). Exit status 0 = pass. Screenshots go
to --out.
"""
import argparse
import array
import base64
import hashlib
import json
import math
import os
import pathlib
import re
import shlex
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import smoke_test as st                 # noqa: E402  (its checks and links)
import fetch_birriasdr as birria        # noqa: E402  (BirriaSDR's release)

ROOT = st.ROOT
TEMPLATE = ROOT / "build" / "linux-check"
# the device's model (--memory): GB of DRAM, and of UFS (MODELS: as sold)
MODELS = {4: 64, 8: 64, 16: 128}
MEMORY_GB, UFS_GB = 4, 64
MIC_HZ, MIC_PEAK = 440, 1638            # the microphone's file: -26 dBFS
KMSG = re.compile(r"^\[\s*\d+\.\d+\]")
# ... and one the kernel printed into the middle of a command's line (a
# warning on the console as the line went out: dw_mmc's "Interrupt latency"
# now and then), taken out with its newline so the line is whole again
KMSG_IN = re.compile(r"\[\s*\d+\.\d+\] [^\n]*\n")
# terminal escapes: CSI (with intermediates: agetty's \e[!p), OSC (\e]104\a),
# and the cursor's save and restore (\e7, \e8: U-Boot's query of the
# terminal's size wraps its other output, in the middle of a line now and
# then)
ESC = re.compile(r"\x1b(?:\[[0-?]*[ -/]*[@-~]"            # CSI
                 r"|\][^\x07\x1b]*(?:\x07|\x1b\\)"        # OSC
                 r"|[78])")                                # \e7, \e8


def text_of(path):
    """the file's text, without terminal escapes (ESC)"""
    raw = path.read_bytes() if path.exists() else b""
    return ESC.sub("", raw.decode("utf-8", "replace"))


def wait_text(path, pattern, timeout, after=0):
    """@pattern in the file (from byte @after on), within @timeout s"""
    end = st.pace() + timeout
    while st.pace() < end:
        if re.search(pattern, text_of(path)[after:]):
            return True
        time.sleep(0.5)
    return False


class Console:
    """Linux's console (UART0): a command, and what it printed"""

    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(str(path))
        self.lock = threading.Lock()
        self.buf = ""
        self.n = 0
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        while True:
            try:
                chunk = self.s.recv(1 << 16)
            except OSError:
                return
            if not chunk:
                return
            with self.lock:                 # (an escape may be split:
                self.buf += chunk.decode("utf-8", "replace")  # read whole)

    def run(self, command, timeout=30):
        """@command's output lines (not the kernel's), or None"""
        self.n += 1
        begin, end = f"@@B{self.n}", f"@@E{self.n}"
        with self.lock:
            start = len(self.buf)
        # the markers come out whole, but are not whole in the echo
        self.s.sendall(f'echo "@@"B{self.n}; {command}; '
                       f'echo "@@"E{self.n}\r'.encode())
        deadline = st.pace() + timeout
        while st.pace() < deadline:
            with self.lock:
                text = self.buf[start:].replace("\r", "")
            # (the kernel's messages go first: one may split an escape)
            text = ESC.sub("", KMSG_IN.sub("", text))
            lines = text.split("\n")
            if any(line.strip() == end for line in lines):
                out, inside = [], False
                for line in lines:
                    if line.strip() == begin:
                        inside = True
                    elif line.strip() == end:
                        break
                    elif inside and not KMSG.match(line):
                        out.append(line)
                return out
            time.sleep(0.2)
        return None

    def send(self, command):
        self.s.sendall(command.encode() + b"\r")

    def ready(self, timeout=60):
        """a shell that answers: what is typed before getty and the shell
        are up is thrown away"""
        end = st.pace() + timeout
        while st.pace() < end:
            if self.run("true", 3) is not None:
                return True
        return False


# what the MCU's log says of the headphone jack: a plug, its mic, its buttons
MCU_HEADSET = re.compile(r"Headphones status changed: (\d+)")
# run on the device: the states of the jack's input device in Linux (the one
# with a headphone and a microphone switch) as they come, for 5 minutes: the
# two switches, then the keys held on it (EVIOCGSW, EVIOCGKEY)
JACK_WATCH = """import fcntl, glob, time
for p in glob.glob("/sys/class/input/event*/device/capabilities/sw"):
    if int(open(p).read().split()[-1], 16) & 0x14 == 0x14:
        dev = open("/dev/input/" + p.split("/")[4], "rb")
def bits(nr, size):
    return int.from_bytes(fcntl.ioctl(dev, 0x80004500 | size << 16 | nr,
                                      bytes(size)), "little")
last, end = None, time.monotonic() + 300
while time.monotonic() < end:
    sw, keys = bits(0x1b, 8), bits(0x18, 96)
    now = [sw >> 2 & 1, sw >> 4 & 1] + [k for k in range(768) if keys >> k & 1]
    if now != last:
        print(*now, flush=True)
    last = now
    time.sleep(0.05)
"""


# run on the device: each channel of a recording (its first @2 frames left
# out): its peak (of full scale) and its tone's frequency, as tone_hz() has it
TONES = """import array, sys, wave
w = wave.open(sys.argv[1])
pcm = array.array("h", w.readframes(w.getnframes()))
for c in range(w.getnchannels()):
    s = pcm[c::w.getnchannels()][int(sys.argv[2]):]
    at = [i - s[i] / (s[i] - s[i - 1]) for i in range(1, len(s))
          if s[i - 1] < 0 <= s[i]]
    d = sorted(b - a for a, b in zip(at, at[1:]))
    print("tone", round(max(map(abs, s), default=0) / 32768, 4),
          round(48000 / d[len(d) // 2], 1) if d else 0)
"""


def os_build():
    builds = sorted((p for p in (ROOT / "firmware" / "os").glob("*/os.json")),
                    key=lambda p: int(p.parent.name)
                    if p.parent.name.isdigit() else -1)
    return json.loads(builds[-1].read_text())["build"] if builds else None


def template_ok():
    try:
        return (TEMPLATE / "sd.img").exists() and \
            json.loads((TEMPLATE / "card.json").read_text())["build"] == \
            os_build()
    except (OSError, ValueError, KeyError):
        return False


def gadget_serial(con, path):
    """a line from Linux to the computer's end of the gadget's serial port,
    and one back (the computer's end: the host's chardev, @path): (whether
    both came, what did)"""
    s = socket.socket(socket.AF_UNIX)
    s.connect(str(path))                    # (the computer raises DTR)
    s.settimeout(0.5)
    try:
        # one shell holds the tty open, so that its raw mode stays
        con.run("rm -f /tmp/from-pc; (sudo sh -c 'exec 3<>/dev/ttyGS0; "
                "stty raw -echo <&3; echo to-the-pc >&3; "
                "timeout 30 head -c 11 <&3 > /tmp/from-pc' "
                ">/dev/null 2>&1 &)")
        got, end = b"", st.pace() + 20
        while b"to-the-pc" not in got and st.pace() < end:
            try:
                got += s.recv(4096)
            except socket.timeout:
                pass
        s.sendall(b"from-the-pc")
        back = None
        for _ in range(20):
            back = con.run("cat /tmp/from-pc 2>/dev/null; echo")
            if back and back[0] == "from-the-pc":
                break
            time.sleep(1)
        return (b"to-the-pc" in got and bool(back) and
                back[0] == "from-the-pc", f"{got[-40:]!r} / {back}")
    finally:
        s.close()


def tone_hz(pcm):
    """a tone's frequency (48 kHz), by the median time between its rising
    zero crossings: a gap, as a loaded PC makes in the sound, moves nothing"""
    at = [i - pcm[i] / (pcm[i] - pcm[i - 1]) for i in range(1, len(pcm))
          if pcm[i - 1] < 0 <= pcm[i]]
    times = sorted(b - a for a, b in zip(at, at[1:]))
    return round(48000 / times[len(times) // 2], 1) if times else 0


def wav_tone(path, after=0):
    """the sound in a WAV file from QEMU's wav backend (S16 stereo, its data
    after a 44-byte header that is finished only at the end), past the
    file's first @after bytes: (its seconds, from the first sample above
    silence to the last; the left channel's frequency), or None"""
    try:
        data = path.read_bytes()
    except OSError:
        return None
    data = data[max(0, after - 44):]    # (whole frames: the header's too)
    n = (len(data) - 44) // 4
    if n <= 0:
        return None
    left = struct.unpack(f"<{2 * n}h", data[44:44 + 4 * n])[::2]
    loud = [i for i, v in enumerate(left) if abs(v) > 300]
    if not loud:
        return None
    a, b = loud[0], loud[-1]
    return round((b - a) / 48000, 3), tone_hz(left[a:b])


def mic_wav(path):
    """what the internal microphone hears: 3 s of MIC_HZ, mono, 48 kHz"""
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(48000)
        w.writeframes(b"".join(
            struct.pack("<h", round(MIC_PEAK * math.sin(
                2 * math.pi * MIC_HZ * i / 48000))) for i in range(3 * 48000)))


def png_lit(path):
    """a PNG's (width, height), as QEMU's screendump writes one, and the
    share of its rows' bytes (decompressed, filtered) that are not 0: none
    in a black picture"""
    try:
        data = path.read_bytes()
    except OSError:
        return None, 0.0
    p, idat, size = 8, b"", None
    while data[:8] == b"\x89PNG\r\n\x1a\n" and p + 8 <= len(data):
        n, kind = struct.unpack(">I4s", data[p:p + 8])
        if kind == b"IHDR":
            size = struct.unpack(">II", data[p + 8:p + 16])
        elif kind == b"IDAT":
            idat += data[p + 8:p + 8 + n]
        p += 12 + n
    raw = zlib.decompress(idat) if idat else b""
    return size, 1 - raw.count(0) / len(raw) if raw else 0.0


def png_pixels(path, points):
    """the RGB at each (x, y) of an 8-bit RGB or RGBA PNG (QEMU's
    screendump), its rows' filters undone; None if it cannot be read"""
    try:
        data = path.read_bytes()
    except OSError:
        return None
    p, idat, w, h, bpp = 8, b"", 0, 0, 3
    while data[:8] == b"\x89PNG\r\n\x1a\n" and p + 8 <= len(data):
        n, kind = struct.unpack(">I4s", data[p:p + 8])
        if kind == b"IHDR":
            w, h, _, ctype = struct.unpack(">IIBB", data[p + 8:p + 18])
            bpp = 4 if ctype == 6 else 3
        elif kind == b"IDAT":
            idat += data[p + 8:p + 8 + n]
        p += 12 + n
    if not idat:
        return None
    raw, stride, rows = zlib.decompress(idat), w * bpp, []
    prev = bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            up, c = prev[x], prev[x - bpp] if x >= bpp else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + up) & 255
            elif f == 3:
                line[x] = (line[x] + (a + up) // 2) & 255
            elif f == 4:
                q = a + up - c
                pa, pb, pc = abs(q - a), abs(q - up), abs(q - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else
                                      up if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return [tuple(rows[y][x * bpp:x * bpp + 3]) for x, y in points]


def sniffed(lines):
    """scripts/wifi_sniff.py's findings: by kind, then address (and what)"""
    s = {"from": {}, "to": {}, "name": {}, "signal": {}, "bss": {},
         "beacons": {}, "rate": {}, "freq": [], "eapol": {}, "identity": {},
         "dhcp": {}, "dns": set(), "http": set(), "post": set(), "sec": {}}
    for line in lines or []:
        w = line.split(" ")
        try:
            if w[0] in ("from", "eapol") and len(w) == 4:
                s[w[0]][w[1], w[2]] = int(w[3])
            elif w[0] in ("identity", "dhcp") and len(w) >= 3:
                s[w[0]][w[1]] = " ".join(w[2:])
            elif w[0] == "dns" and len(w) == 3:
                s["dns"].add((w[1], w[2]))
            elif w[0] in ("http", "post") and len(w) == 5:
                s[w[0]].add(tuple(w[1:]))
            elif w[0] in ("to", "signal", "beacons", "rate") and len(w) == 3:
                s[w[0]][w[1]] = int(w[2])
            elif w[0] in ("name", "bss", "sec") and len(w) >= 3:
                s[w[0]][w[1]] = " ".join(w[2:])
            elif w[0] == "freq" and len(w) == 2:
                s["freq"].append(int(w[1]))
        except ValueError:
            pass
    return s


def sbc_tone(path):
    """the frequency (Hz) and the length (s) of the tone in an SBC stream:
    decoded with ffmpeg, its loudest stretch; or None (no ffmpeg, no
    stream)"""
    if not shutil.which("ffmpeg") or not path.exists():
        return None
    out = subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error",
                          "-f", "sbc", "-i", str(path), "-f", "s16le", "-ac",
                          "1", "-ar", "48000", "-"], capture_output=True)
    pcm = array.array("h")
    pcm.frombytes(out.stdout[:len(out.stdout) & ~1])
    peak = max((abs(v) for v in pcm), default=0)
    if out.returncode or peak < 50:
        return None
    loud = [i for i, v in enumerate(pcm) if abs(v) > peak * 0.3]
    seg = pcm[loud[0]:loud[-1]]
    if len(seg) < 4800:
        return None
    return tone_hz(seg), round(len(seg) / 48000, 2)


def serve(files):
    """@files (name: path) on this PC's loopback, which the device reaches
    through passt's gateway: the server (its port, server_address[1])"""
    import http.server

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            path = files.get(self.path.lstrip("/"))
            if not path:
                self.send_error(404)
                return
            data = pathlib.Path(path).read_bytes()
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def sdr_checks(check, con, qlog):
    """the Wi-Fi chip lent to an SDR app as FlipCTL lends it: BirriaSDR's
    release (scripts/fetch_birriasdr.py) and scripts/sdr_read.py sent in
    through passt's gateway, which take the chip as the FPV Receiver does
    (FlipCTL's mt7921 claim, birria_burst), read with libbirriasdr and give
    the chip back"""
    if not birria.fetched():
        print("      (the SDR's checks not run: BirriaSDR's release not "
              "fetched, scripts/fetch_birriasdr.py)")
        return
    server = serve({"libbirriasdr.so.0.1.0":
                    birria.DIR / "libbirriasdr.so.0.1.0",
                    "birria_burst": birria.DIR / "birria_burst",
                    "sdr_read.py": ROOT / "scripts" / "sdr_read.py"})
    mark = len(text_of(qlog))
    out = con.run(
        "mkdir -p /tmp/sdr && cd /tmp/sdr && G=$(ip route | awk "
        "'/default/{print $3; exit}') && for f in libbirriasdr.so.0.1.0 "
        "birria_burst sdr_read.py; do curl -sS -o $f "
        f"http://$G:{server.server_address[1]}/$f; done; chmod +x "
        "birria_burst; python3 sdr_read.py /tmp/sdr/libbirriasdr.so.0.1.0 "
        "--burst /tmp/sdr/birria_burst; for i in $(seq 90); do nmcli -t -f "
        "DEVICE,STATE dev | grep -q '^wlx000ce7464f02:disconnected$' && "
        "break; sleep 1; done; nmcli -t -f DEVICE,STATE dev | grep '^wlx'",
        360) or []
    server.shutdown()
    found = {w[0]: w[1:] for w in (line.split() for line in out) if w}
    check("SDR: FlipCTL lends the Wi-Fi chip to an app (its mt7921 claim, "
          "as to its FPV Receiver): the drivers off, the chip power-cycled, "
          "its node the app's", found.get("claim", [])[:1] == ["200"],
          str(out[:2]))
    burst = found.get("burst", [])
    check("... BirriaSDR's burst patch (birria_burst): the descriptor's RAM "
          "copy, 0x84 at burst 3, and Linux enumerates the chip again",
          len(burst) == 3 and burst[0] != burst[1] and burst[2] == "3" and
          wait_text(qlog, r"descriptor as patched: 0x84 at burst 3", 5, mark),
          str(burst))
    reads = [line.split()[1:] for line in out if line.startswith("read ")]
    want = [(["40", "2437", "2", "16"], [-40, -52]),
            (["10", "2427", "2", "32"], [-40]),
            (["80", "5510", "2", "16"], [-46])]

    def read_ok(got, head, levels):
        try:
            dbfs = [float(x) for x in got[4:]]
        except ValueError:
            return False
        return (got[:4] == head and len(dbfs) == len(levels) + 1 and
                all(abs(a - b) <= 1.5 for a, b in zip(dbfs, levels)) and
                dbfs[-1] < -90)

    check("... libbirriasdr boots BirriaSDR's program (v0.1.0-flipperone.3) "
          "by the chip's ROM and reads at 40, 10 and 80 MSps: the scene's "
          "carriers at their offsets and levels (2425 MHz at -40 dBFS, "
          "2452.5 MHz 12 dB below, 5500 MHz), the program done (state 2)",
          len(reads) == 3 and
          all(read_ok(g, *w) for g, w in zip(reads, want)) and
          wait_text(qlog, r"BirriaSDR's program \(v0\.1\.0-flipperone\.3\) "
                    r"running", 5, mark), str(reads))
    a = found.get("async", [])          # (how many in its 3 s, the PC decides)
    check("... a recovering read at 20 MSps, cancelled: its samples without "
          "a gap, the program stopped (STOP, state 3)",
          len(a) == 3 and a[0].isdigit() and int(a[0]) >= 100000 and
          a[1:] == ["0", "0"] and
          wait_text(qlog, r"the SDR's stream stopped after", 5, mark), str(a))
    # (NetworkManager's in its own time: an rfkill block while it brings the
    # interface up waits for it, as on the device)
    check("... and given back: the Wi-Fi's again, its driver (mt7921u), its "
          "interface NetworkManager's, disconnected",
          found.get("released", [])[:1] == ["mt7921u"] and
          out[-1:] == ["wlx000ce7464f02:disconnected"], str(out[-2:]))


DIAG_SCENARIOS = ["catcher", "redirect-2g", "null-cipher", "nr-catcher",
                  "commute"]


SMS_FRIEND = "+99955507788"             # (cell_air.py's FRIEND)


def friend_listens(d):
    """the modem's SMS taken and sent back (cell_air.py), until
    friend_hangs_up(): on a busy PC the device takes minutes to send one"""
    friend = subprocess.Popen(
        [sys.executable, str(ROOT / "scripts" / "cell_air.py"), "-n", d.name,
         "--listen", "1800", "--echo"], stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True)
    friend.said = friend.stdout.readline()          # (connected)
    return friend


def friend_hangs_up(friend):
    """what it heard"""
    friend.terminate()
    return friend.said + friend.communicate()[0]


def modem_data_by_itself(con):
    """whether Flipper OS connects the modem's data by itself: from build
    2513 its NetworkManager's gsm profile, `cellular`, has no APN (so the
    one the network hands out at attach) and autoconnects; 2512's and older
    (cellular-vodafone-uk, Vodafone's APN) waited for an `up`"""
    return (con.run("nmcli -t -f TYPE,AUTOCONNECT connection show | "
                    "grep -c '^gsm:yes$'", 30) or ["0"])[0] != "0"


def sms_list(con):
    """ModemManager's SMS: each one's number, text, state and storage"""
    out = con.run(
        "for p in $(mmcli -m 0 --messaging-list-sms -K | awk -F': ' "
        "'/sms.value/{print $2}'); do mmcli -s ${p##*/} -K | awk -F' *: ' "
        "'/sms.content.number|sms.content.text|sms.properties.state|"
        "sms.properties.storage /{printf \"%s|\", $2} END{print \"\"}'; "
        "done", 60) or []
    return [line.rstrip("|").split("|") for line in out if line]


def sms_checks(check, con, d, qlog):
    """the modem's SMS (QMI's WMS, as ModemManager uses it): cell_air.py's
    silent-sms and sim-ota: the friend's SMS stored in the module's memory
    (ModemManager's default, ME), the silent one (Type 0) thrown away, the
    two for the SIM (data download) the SIM's; one sent (ModemManager's
    create and send: WMS Raw Send) reaching the air, which sends it back
    (cell_air.py --echo); the friend's deleted (WMS Delete); the module's
    memory as the device's modem-sms.json keeps it"""
    qmark = len(text_of(qlog))
    air = subprocess.run(
        [sys.executable, str(ROOT / "scripts" / "cell_air.py"), "-n", d.name,
         "silent-sms", "sim-ota"], capture_output=True, text=True,
        timeout=180)
    (d / "cell-air-sms.log").write_text(air.stdout + air.stderr)
    con.run("for i in $(seq 30); do mmcli -m 0 --messaging-list-sms | "
            "grep -q received && break; sleep 1; done; sleep 3", 60)
    got = sms_list(con)
    log = re.findall(r"rm520n: SMS: (.*)", text_of(qlog)[qmark:])
    check("the modem's SMS (QMI's WMS): cell_air.py's friend's SMS stored "
          "in the module's memory and listed by ModemManager; the silent "
          "one (Type 0) thrown away, the two for the SIM (data download) "
          "the SIM's",
          air.returncode == 0 and
          got == [[SMS_FRIEND, "See you at 8", "received", "me"]] and
          log == [f"from {SMS_FRIEND} (no class), stored: ME 0",
                  "Type 0 from +99955501234: acknowledged, thrown away",
                  "(U)SIM data download from +99900000200: the SIM's",
                  "(U)SIM data download from +99955501234: the SIM's"],
          f"{got} {log} air {air.returncode}")
    qmark = len(text_of(qlog))
    listener = friend_listens(d)
    sent = con.run(
        "P=$(sudo mmcli -m 0 --messaging-create-sms=\"text='Hello from a "
        f"Flipper One',number='{SMS_FRIEND}'\" | grep -o 'SMS/[0-9]*'); "
        "sudo mmcli -s ${P##*/} --send >/dev/null 2>&1; echo $?; "
        "mmcli -s ${P##*/} -K | awk -F' *: ' '/properties.state |"
        "message-reference/{print $2}' | xargs; for i in $(seq 30); do "
        "[ $(mmcli -m 0 --messaging-list-sms | grep -c received) -ge 2 ] && "
        "break; sleep 1; done", 120) or []
    heard = friend_hangs_up(listener)
    (d / "cell-air-listen.log").write_text(heard)
    got = sms_list(con)
    check("... one sent (ModemManager's create and send: WMS Raw Send): "
          "the air takes it (its TP-MR 1) and sends it back, received",
          sent == ["0", "sent 1"] and
          f"the modem's SMS to {SMS_FRIEND} (TP-MR 1): 'Hello from a "
          "Flipper One'" in heard and
          [SMS_FRIEND, "Hello from a Flipper One", "received", "me"] in got,
          f"{sent} {got} {heard[-300:]!r}")
    gone = con.run(
        "for p in $(mmcli -m 0 --messaging-list-sms -K | awk -F': ' "
        "'/sms.value/{print $2}'); do mmcli -s ${p##*/} -K | grep -q "
        "'content.text *: See you at 8' && sudo mmcli -m 0 "
        "--messaging-delete-sms=${p##*/} >/dev/null 2>&1 && echo deleted; "
        "done", 60) or []
    log = re.findall(r"rm520n: SMS: (.*)", text_of(qlog)[qmark:])
    try:
        kept = json.loads((d / "modem-sms.json").read_text())
    except (OSError, ValueError):
        kept = {}
    check("... the friend's deleted (WMS Delete), the module's memory as "
          "the device keeps it (modem-sms.json): the echo alone",
          gone == ["deleted"] and log == [
              f"to {SMS_FRIEND} (TP-MR 1), sent",
              f"from {SMS_FRIEND} (no class), stored: ME 1",
              "1 deleted from ME"] and
          [m[0] for m in kept.get("me", [])] == [1] and kept.get("mr") == 1,
          f"{gone} {log} {kept.get('me')} {kept.get('mr')}")


def push_script(con, path, dest):
    """a script of this PC's onto the device (the console's: no network)"""
    blob = base64.b64encode(path.read_bytes()).decode()
    con.run(f"rm -f {dest}.b64", 30)
    for k in range(0, len(blob), 2000):
        con.run(f"echo {blob[k:k + 2000]} >> {dest}.b64", 30)
    con.run(f"base64 -d {dest}.b64 > {dest}", 30)


def sms_at_checks(check, con, d, qlog, up="registered"):
    """the modem's SMS over AT (TS 27.005), as an app uses them with
    ModemManager stopped (masked: D-Bus would start it again, and it would
    read the port too) (scripts/modem_at.py on its AT port): text mode,
    the memories (the echo of sms_checks' there, unread); one sent (+CMGS),
    which the air sends back: +CMTI, read (+CMGR); one written as a PDU
    (+CMGW) and sent from the memory (+CMSS); then all deleted (+CMGD's
    flag 4); ModemManager again, @up (registered; connected where Flipper
    OS connects the data by itself), no SMS"""
    import cell_air
    push_script(con, ROOT / "scripts" / "modem_at.py", "/tmp/modem_at.py")
    text = "PDU mode"
    tpdu = bytes([0x11, 0, len(SMS_FRIEND) - 1]) + \
        cell_air.sms_digits(SMS_FRIEND) + bytes([0, 0, 0xa7, len(text)]) + \
        cell_air.gsm7(text)
    listener = friend_listens(d)
    cmds = ["ATE0", "AT+CMGF=1", "AT+CSCS=\"GSM\"", "AT+CSDH=1",
            "AT+CPMS?", "AT+CMGL=\"ALL\"",
            f"AT+CMGS=\"{SMS_FRIEND}\"", ">Hi from AT", "wait:CMTI:40",
            "AT+CMGR=0", "AT+CMGF=0", f"AT+CMGW={len(tpdu)}",
            ">00" + tpdu.hex().upper(), "AT+CMSS=2", "wait:CMTI:40",
            "AT+CMGD=0,4", "AT+CPMS?"]
    got = con.run(
        "sudo systemctl mask --runtime --now ModemManager >/dev/null 2>&1; "
        "sleep 2; sudo python3 /tmp/modem_at.py " +
        " ".join(shlex.quote(c) for c in cmds) + "; sudo systemctl unmask "
        "--runtime ModemManager >/dev/null 2>&1; sudo systemctl start "
        "ModemManager; for i in $(seq 90); do mmcli "
        f"-m 0 2>/dev/null | grep -q 'state: .*{up}' && break; sleep 1; "
        "done; mmcli -m 0 --messaging-list-sms | tail -1", 300) or []
    heard = friend_hangs_up(listener)
    (d / "cell-air-at.log").write_text(heard)
    want = [
        "OK", "OK", "OK", "OK",
        '+CPMS: "ME",1,255,"ME",1,255,"ME",1,255', "OK",
        '+CMGL: 1,"REC UNREAD","+99955507788",,"26/11/30,18:00:00+00",145,24',
        "Hello from a Flipper One", "OK",
        ">", "+CMGS: 2", "OK", '+CMTI: "ME",0',
        '+CMGR: "REC UNREAD","+99955507788",,"26/11/30,18:00:00+00",145,4,0,'
        '0,"+99900000100",145,10', "Hi from AT", "OK",
        "OK", ">", "+CMGW: 2", "OK", "+CMSS: 3", "OK", '+CMTI: "ME",3',
        "OK", '+CPMS: "ME",0,255,"ME",0,255,"ME",0,255', "OK",
        "No sms messages were found"]
    # (ModemManager may have read the first echo over AT too, at its +CMTI)
    got = [re.sub(r'^(\+CMGL: 1,)"REC READ"', r'\1"REC UNREAD"', line.strip())
           for line in got]
    check("the modem's SMS over AT (27.005, ModemManager stopped): text mode "
          "lists the echo; one sent (+CMGS), the air's echo told (+CMTI) and "
          "read (+CMGR); one written as a PDU (+CMGW) and sent from the "
          "memory (+CMSS), echoed too; all deleted (+CMGD); ModemManager "
          "again, no SMS",
          got == want and
          "(TP-MR 2): 'Hi from AT'" in heard and
          "(TP-MR 3): 'PDU mode'" in heard,
          f"{got} {heard[-300:]!r}")

def fetch(con, path):
    """a small file of the device's, over its console (no network here):
    again if one of the kernel's messages came in the middle of it"""
    for _ in range(5):
        want = con.run(f"sudo sha256sum < {path} | cut -d' ' -f1", 60) or [""]
        text = "".join(con.run(f"sudo base64 -w 2000 {path}", 90) or [])
        try:
            raw = base64.b64decode(text, validate=True)
        except ValueError:
            continue
        if hashlib.sha256(raw).hexdigest() == want[0].strip():
            return raw
    return b""


def diag_frames(raw):
    """a QMDL's log packets (DIAG's frames, unescaped, their CRCs checked):
    each its code and body, the timestamp dropped"""
    import modem_diag
    out = []
    for part in raw.split(b"\x7e"):
        data = modem_diag.unframe(part) if part else None
        if data and data[0] == 0x10 and len(data) >= 16:
            out.append((int.from_bytes(data[6:8], "little"), data[16:]))
    return out


def diag_checks(check, con, d, qlog):
    """the modem's DIAG (ttyUSB0), as the RM520N's firmware serves it:
    scripts/modem_diag.py sent in (the console's: no network here) asks its
    version, build and log ranges, then logs with Rayhunter's mask while
    scripts/cell_air.py plays an IMSI catcher, a 2G redirect, a null cipher,
    a 5G catcher and a commute; the packets as they were played, none lost
    (NR's RRC among them); ModemManager
    sends the port nothing; QMI's cell where the commute ended"""
    import modem_diag
    blob = base64.b64encode((ROOT / "scripts" / "modem_diag.py")
                            .read_bytes()).decode()
    con.run("rm -f /tmp/diag.b64", 30)
    for k in range(0, len(blob), 2000):
        con.run(f"echo {blob[k:k + 2000]} >> /tmp/diag.b64", 30)
    qmark = len(text_of(qlog))
    got = con.run("base64 -d /tmp/diag.b64 > /tmp/modem_diag.py && sudo "
                  "python3 /tmp/modem_diag.py info", 60) or []
    before = text_of(qlog)[:qmark].count("rm520n: DIAG: command")
    check("the modem's DIAG (ttyUSB0, modem_diag.py info): its version "
          "(SDX62), its build (RM520NGLAAR03A07M4G), its log items by "
          "equipment ID (LTE's and NR's 0xB: 0x9ff); and ModemManager had "
          "sent it nothing (its Quectel plugin lists the port as ignored)",
          got == ["version Jan 14 2025 09:27:12 SDX62",
                  "build RM520NGLAAR03A07M4G",
                  "ranges 1:0x847 4:0xff7 5:0xff7 7:0xb5e a:0x392 b:0x9ff "
                  "d:0x207"] and before == 0, f"{got} {before}")
    con.send("sudo python3 /tmp/modem_diag.py capture --seconds 75 --out "
             "/tmp/cap.qmdl > /tmp/cap.log 2>&1 &")
    air = subprocess.run(
        [sys.executable, str(ROOT / "scripts" / "cell_air.py"), "-n", d.name,
         "--wait"] + DIAG_SCENARIOS, capture_output=True, text=True,
        timeout=300)
    (d / "cell-air.log").write_text(air.stdout + air.stderr)
    st.until(lambda: "captured" in "".join(
        con.run("tail -1 /tmp/cap.log", 30) or []), 150)
    log = con.run("grep -v '^log ' /tmp/cap.log; grep -c '^log ' "
                  "/tmp/cap.log; grep -E 'Identity Request|TAU Reject|EEA0|"
                  "PCI 37 ' /tmp/cap.log | sort | uniq -c", 60) or []
    raw = fetch(con, "/tmp/cap.qmdl")
    live = diag_frames(raw)
    (d / "cap.qmdl").write_bytes(raw)
    played = d / "played.qmdl"
    subprocess.run([sys.executable, str(ROOT / "scripts" / "cell_air.py"),
                    "--qmdl", str(played)] + DIAG_SCENARIOS,
                   stdout=subprocess.DEVNULL)
    want = [f for f in diag_frames(played.read_bytes())
            if f[0] in modem_diag.RAYHUNTER]
    check("... logs with Rayhunter's mask while cell_air.py plays an IMSI "
          "catcher (its Identity Request, TAU Reject #15), a 2G redirect, a "
          "null cipher (EEA0), a 5G catcher and a commute: every packet of "
          "the codes on, as played (LTE RRC v26, NR RRC v0x1a, NAS in the "
          "clear), and no other",
          air.returncode == 0 and len(want) > 100 and live == want and
          log[:1] == ["logging 17 codes"], f"{len(live)} of {len(want)}, "
          f"{log}, air {air.returncode}")
    # ... and Rayhunter's own verdicts on the capture, if its check tool is
    # here (RAYHUNTER_CHECK: rayhunter-check, cargo's, from EFF's source)
    tool = os.environ.get("RAYHUNTER_CHECK")
    if tool and os.access(tool, os.X_OK):
        rh = subprocess.run([tool, "-p", str(d / "cap.qmdl")],
                            capture_output=True, text=True, timeout=120)
        warn = re.findall(r"WARNING \(Severity: (\w+)\) - \S+ \S+ \S+ "
                          r"([^(]+?) \(", rh.stdout + rh.stderr)
        check("... Rayhunter's check on the capture (RAYHUNTER_CHECK): the "
              "catcher's IMSI request Low (it knows no home PLMN), the 2G "
              "redirect High, the null cipher High (NAS's, RRC's)",
              [w[0] for w in warn] == ["Low", "High", "High", "High"] and
              "Detected 2G downgrade" in warn[1][1] and
              "null cipher" in warn[2][1] + warn[3][1], str(warn))
    else:
        print("      (Rayhunter's verdicts not checked: no RAYHUNTER_CHECK)")
    cell = con.run("sudo qmicli -p -d /dev/cdc-wdm0 "
                   "--nas-get-cell-location-info | grep -E 'Tracking Area "
                   "Code|Physical Cell ID|EUTRA Absolute' | xargs", 60) or []
    check("... and the modem's cell, as QMI gives it, the commute's last "
          "(TAC 10785, PCI 305, EARFCN 3050: band 7)",
          cell == ["Tracking Area Code: 10785 EUTRA Absolute RF Channel "
                   "Number: 3050 (E-UTRA band 7: 2600) Physical Cell ID: 305"],
          str(cell))
    return live


def lora_checks(check, d):
    """the LoRa module on the GPIO header (run --lora): its own RP2350 with
    Meshtastic's firmware for the Pico 2, an SX1262 on its SPI, and the air
    around it (scripts/lora_air.py, its mesh's bot and repeater); Flipper
    OS speaks Meshtastic's serial API to it with scripts/lora_mesh.py, sent
    in through passt's gateway"""
    linux, qlog, air = d / "linux.log", d / "qemu.log", d / "air.log"
    if not check("Flipper OS reaches its login",
                 wait_text(linux, r"login:", 1200)):
        return None
    con = Console(d / "linux.sock")
    if not check("its console answers", con.ready(300)):
        return con
    server = serve({"lora_mesh.py": ROOT / "scripts" / "lora_mesh.py"})
    mesh = "sudo timeout 300 python3 /tmp/lora_mesh.py"
    usb = "/sys/bus/usb/devices/1-1.1"
    got = con.run(
        "for i in $(seq 240); do [ -e /dev/ttyACM0 ] && break; sleep 1; "
        f"done; cat {usb}/idVendor {usb}/idProduct; ls {usb}:1.0/tty; "
        "G=$(ip route | awk '/default/{print $3; exit}'); curl -sS -o "
        f"/tmp/lora_mesh.py http://$G:{server.server_address[1]}/"
        f"lora_mesh.py && {mesh} info | grep '^me '", 500) or []
    server.shutdown()
    me = got[-1].split() if got else []
    node = me[1] if len(me) == 4 and re.fullmatch(r"![0-9a-f]{8}", me[1]) \
        else None
    check("the LoRa module on the GPIO header's USB (the board's hub, its "
          "port 1.1): its RP2350, Meshtastic's firmware for the Pico 2 "
          "(2e8a:000f), cdc_acm's ttyACM0; its serial API (lora_mesh.py "
          "info) gives its node, and no region yet (a new node's)",
          got[:3] == ["2e8a", "000f", "ttyACM0"] and node is not None and
          me[2:] == ["UNSET", "LONG_FAST"], str(got))
    if node is None:
        return con
    qmark = len(text_of(qlog))
    up = guest_uptime(con)
    # (its reboot: its USB device's number changes, or it is gone, which
    # may be for less than a second)
    got = con.run(
        f"n=$(cat {usb}/devnum); {mesh} region EU_868 | tail -1; for i in "
        f"$(seq 240); do [ \"$(cat {usb}/devnum 2>/dev/null)\" != \"$n\" ] "
        "&& break; sleep 0.5; done; for i in $(seq 300); do "
        "[ -e /dev/ttyACM0 ] && break; sleep 1; done; "
        f"sleep 3; {mesh} info | grep '^me '", 700) or []
    later = guest_uptime(con)
    check("... `region EU_868` (set_config, an AdminMessage to its own "
          "node): the module reboots, the chip alone, its USB gone and back "
          "and Linux up all along; then EU_868's LongFast, the same node",
          got[:1] == ["region EU_868 set: the module restarts"] and
          got[-1:] == [f"me {node} EU_868 LONG_FAST"] and
          wait_text(qlog, r"lora-mcu: the chip's own reset", 5, qmark) and
          "the RK3576 starts again" not in text_of(qlog)[qmark:] and
          up is not None and later is not None and later[0] > up[0],
          str(got))
    amark = len(text_of(air))
    got = con.run(f"{mesh} send 'hello from linux_check' --wait 180 --answer "
                  "'heard: hello' | grep -v '^node '", 400) or []
    pid = next((line.split()[1] for line in got if line.startswith("sent ")),
               None)
    check("... a text to the channel (lora_mesh.py send): the SX1262 sends it "
          "at 869.525 MHz, SF11, 250 kHz (LongFast's), the mesh's repeater "
          "floods it (the module's implicit ack), and the bot's answer comes "
          "back to Flipper OS",
          pid is not None and f"ack {pid}" in got and
          "text !e7e70001 > ^all Emulator Bot heard: hello from linux_check"
          in got and
          wait_text(air, rf"TX 869\.525 MHz SF11 250 kHz: {node} > \^all id "
                    rf"{pid} hop 3/3: text 'hello from linux_check'", 5,
                    amark) and
          wait_text(qlog, r"sx1262: TX \d+ bytes at 869\.525 MHz, SF11, "
                    r"250 kHz", 5, qmark), str(got))
    for _ in range(4):
        got = con.run(f"{mesh} send ping --to '!e7e70001' --wait 180 --answer "
                      "'heard: ping' | grep -v '^node '", 400) or []
        if not re.search(r"nak \w+ NO_KEY", "\n".join(got)):
            break
        time.sleep(40)                  # (the bot's node info, with its key,
        #                                 not heard yet: it comes every 2 min)
    pid = ([line.split()[1] for line in got if line.startswith("sent ")] or
           [None])[-1]                      # (sent again after a PKI NAK)
    # (Meshtastic sends a direct message with PKI alone: X25519 between the
    # two nodes' keys, AES-256-CCM; the bot asks for the module's key, from
    # its node info, if it has not heard it yet, and the module sends again)
    check("... and one to the bot alone, PKI's (the nodes' keys from their "
          "node info): the bot's ack, and its answer to the module's node",
          pid is not None and f"ack {pid}" in got and
          f"text !e7e70001 > {node} Emulator Bot heard: ping" in got,
          str(got))
    return con


def ufs_aus():
    """the UFS's 4 MiB allocation units, as the machine has them (64 GB:
    15258; 128 GB: 30517)"""
    return UFS_GB * 10**9 // (4 << 20)


def dram_range():
    """what the kernel says of its memory: all of the DRAM past TF-A's
    2 MiB, one range (the RK3576's DRAM port has no hole)"""
    end = 0x40000000 + (MEMORY_GB << 30) - 1
    return rf"node\s+0: \[mem 0x0000000040200000-0x{end:016x}\]"


def ufs_scheme():
    """The configuration descriptor the Flipper OS installer writes to this
    UFS (its config/flipperos-ufs.toml for the device's geometry; its own run
    on a factory-fresh one wrote these bytes, log 124): LU 0 the rest, boot
    LUs A and B and recovery in enhanced1, data reliability and thin
    provisioning for all, its boot feature on, a shared WriteBooster buffer"""
    c = bytearray(0xe6)
    c[0], c[1], c[3], c[5], c[6] = 0xe6, 0x01, 1, 1, 0x7f
    c[0x10], c[0x11] = 1, 1
    struct.pack_into(">I", c, 0x12, 0x400)
    for i, (boot, mem, units) in enumerate([(0, 0, ufs_aus() - 40),
                                            (1, 3, 4), (2, 3, 4),
                                            (0, 3, 32)]):
        p = 0x16 + i * 0x1a
        c[p], c[p + 1], c[p + 3] = 1, boot, mem
        struct.pack_into(">I", c, p + 4, units)
        c[p + 8], c[p + 9], c[p + 0xa] = 1, 0x0c, 2
    for i in range(4, 8):
        c[0x16 + i * 0x1a + 9] = 0x0c
    return c.hex()


def guest_uptime(con):
    """the guest's uptime, the host's time halfway through reading it, and
    how long the reading took; or None"""
    t0 = time.time()
    out = con.run("cut -d' ' -f1 /proc/uptime")
    t1 = time.time()
    try:
        return float(out[-1]), (t0 + t1) / 2, t1 - t0
    except (TypeError, ValueError, IndexError):
        return None


def monitor(d, line):
    """a command to the device's QEMU monitor: its answer"""
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(1)
    s.connect(str(d / "monitor.sock"))

    def prompt(until):
        buf = b""
        while not buf.rstrip().endswith(b"(qemu)") and st.pace() < until:
            try:
                buf += s.recv(65536)
            except socket.timeout:
                pass
        return buf.decode("latin1")
    try:
        prompt(st.pace() + 5)
        s.sendall(line.encode() + b"\n")
        return prompt(st.pace() + 5)
    finally:
        s.close()


def upper_ports_checks(check, con, d):
    """the upper ports, USB-A and USB-C2: a keyboard plugged into each (QEMU's
    monitor), as the board powers them (flipper_one.c's flipper_one_upper)"""
    c2 = st.board_of(d) == "f0b1c2"

    def on_port(n, there=True):
        want = "-ge 1" if there else "-eq 0"
        out = con.run(f"for i in $(seq 40); do [ $(lsusb -t | grep -c "
                      f"'Port 00{n}:.*usbhid') {want} ] && break; sleep 0.5; "
                      f"done; lsusb -t | grep -c 'Port 00{n}:.*usbhid'",
                      60) or []
        return out[-1:] == (["1"] if there else ["0"])

    def mux():
        """the mux's interrupts, its port's data role, USB-C2's VBUS
        regulator's use (F0B1C2's)"""
        out = con.run("awk '/hd3ss3220/{s=0; for(i=2;i<=9;i++) s+=$i; print "
                      "\"irqs\", s}' /proc/interrupts; for p in "
                      "/sys/class/typec/port*; do readlink -f $p/device | "
                      "grep -q 2-0047 && echo role $(cat $p/data_role); "
                      "done; sudo cat /sys/kernel/debug/regulator/"
                      "regulator_summary | awk '$1 == \"vusb_typec_up\" "
                      "{print \"vbus\", $2}'", 60) or []
        got = dict(line.split(" ", 1) for line in out if " " in line)
        return got.get("irqs", ""), got.get("role", ""), got.get("vbus", "")

    monitor(d, "device_add usb-kbd,bus=usb-bus.1,port=1.2,id=up-a")
    check("the upper ports: a keyboard plugged into USB-A enumerates on the "
          "hub's port 2 (its VBUS on: Linux's vusb_typea_up, the main "
          "expander's P1_2)", on_port(2))
    irqs, _, _ = mux()
    monitor(d, "device_add usb-kbd,bus=usb-bus.1,port=1.3,id=up-c")
    there = on_port(3)
    n, role, vbus = mux()
    check("... one into USB-C2 on port 3, once the mux has seen it as a sink: "
          "its interrupt (" + ("through the main expander's P0_4" if c2 else
                              "the RK3576's GPIO1_C0") +
          "), the port a host's" +
          (", its VBUS Linux's vusb_typec_up (nMUX_EN low)" if c2 else ""),
          there and n.isdigit() and irqs.isdigit() and int(n) > int(irqs) and
          role.startswith("[host]") and (vbus == "1" or not c2),
          f"{there} irqs {irqs} -> {n}, role {role!r}, vbus {vbus!r}")
    monitor(d, "device_del up-c")
    gone = on_port(3, there=False)
    _, _, vbus = mux()
    check("... pulled out, it is gone" +
          (" and USB-C2's VBUS off again" if c2 else ""),
          gone and (vbus == "0" or not c2), f"{gone} vbus {vbus!r}")
    monitor(d, "device_del up-a")


def charger_checks(check, con, panel):
    """the charger in Linux as Flipper OS 2516 has it: its ADC through IIO
    (iio-hwmon's VBUS, IBUS, VSYS and die temperature, and the battery's
    thermistor on TS, an NCP15XH103 under the board's divider), the
    regulation loops its driver reports, and its health as the battery's
    temperature range has it (the charger's JEITA comparators on TS, which
    slow the charge when cool or warm and stop it when cold or hot): with a
    charger plugged in, the panel's ambient taking the battery through each
    range"""
    c = "/sys/class/power_supply/bq257xx-charger"
    if con.run(f"ls {c}/input_current_regulation_active 2>/dev/null | "
               "wc -l") != ["1"]:
        print("      (the charger's driver reports no ADC: a Flipper OS "
              "before 2516)")
        return
    script = ("h() { for x in /sys/class/hwmon/hwmon*; do "
              "[ \"$(cat $x/name)\" = $1 ] && echo $x; done; }; "
              "a=$(h iio_hwmon); n=$(h ncp15xh103); "
              "g=/sys/class/power_supply/bq28z620-0; "
              "echo $(cat $a/in1_label $a/curr1_label $a/in2_label "
              "$a/temp1_label); "
              "echo $(cat $a/in1_input $a/curr1_input $a/in2_input "
              "$a/temp1_input $n/temp1_input $g/temp /sys/bus/i2c/devices/"
              "2-0045/hwmon/hwmon*/in1_input); "
              f"c={c}; echo $(cat $c/health "
              "$c/input_current_regulation_active "
              "$c/input_voltage_regulation_active "
              "$c/thermal_regulation_active $c/current_now); cat $c/status")

    def read():
        """labels, [VBUS, IBUS, VSYS, die, the thermistor, the gauge's
        temperature (0.1 °C), the INA219's VSYS], [health, regulation
        (input current, input voltage, thermal), current], status"""
        out = con.run(script, 60) or []
        if len(out) != 4:
            return None
        nums, state = out[1].split(), out[2].split()
        if len(nums) != 7 or len(state) != 5 or not all(
                x.lstrip("-").isdigit() for x in nums + state[1:]):
            return None
        return (out[0].split(), [int(x) for x in nums],
                [state[0]] + [int(x) for x in state[1:]], out[3].strip())

    def ntc_ok(r):                      # (the thermistor's table against the
        return abs(r[1][4] - r[1][5] * 100) <= 1500     # gauge's: 1.5 °C)

    r = read()
    check("the charger's ADC in Linux (Flipper OS 2516: IIO, iio-hwmon): on "
          "the battery VBUS and IBUS 0, VSYS as the INA219 reads it, the die "
          "at 30 °C; the battery's thermistor (TS) at the gauge's "
          "temperature; health good, no regulation loop",
          r is not None and r[0] == ["vbus", "ibus", "vsys", "tdie"] and
          r[1][:2] == [0, 0] and abs(r[1][2] - r[1][6]) <= 10 and
          r[1][3] == 30000 and abs(r[1][4] - r[1][5] * 100) <= 500 and
          r[2][:4] == ["Good", 0, 0, 0] and r[3] == "Discharging", str(r))
    panel.send("usb 1")
    on = st.until(lambda: (read() or [0, 0, 0, ""])[3] == "Charging", 30, 1)
    r = read()
    check("... a charger plugged in (3 A): VBUS 5 V, IBUS its 3 A, the input "
          "current held to it (input_current_regulation_active), charging",
          on and r is not None and r[1][0] == 5000 and
          abs(r[1][1] - 3000) <= 30 and r[2][:4] == ["Good", 1, 0, 0] and
          r[2][4] > 0, str(r))
    base = r[2][4] if r else 0
    seen = {}
    for celsius, want in ((10, "Cool"), (50, "Warm"), (65, "Hot"),
                          (-5, "Cold"), (25, "Good")):
        panel.send(f"ambient {celsius}")
        st.until(lambda: (lambda r: r is not None and r[2][0] == want and
                          abs(r[1][5] - celsius * 10) <= 2)(read()), 20, 1)
        seen[celsius] = read()
    got = {k: (v[2][0], v[2][4], v[3]) if v else None
           for k, v in seen.items()}
    slowed = all(got[k] and got[k][2] == "Charging" and
                 0 < got[k][1] < base for k in (10, 50))
    stopped = all(got[k] and got[k][2] == "Not charging" and got[k][1] == 0
                  for k in (65, -5))
    check("... its health as the battery's temperature range has it (cool at "
          "10 °C, warm at 50, hot at 65, cold at -5, good again at 25), the "
          "thermistor following: the charge slowed when cool or warm, "
          "stopped when hot or cold, back when good",
          [got[k] and got[k][0] for k in (10, 50, 65, -5, 25)] ==
          ["Cool", "Warm", "Hot", "Cold", "Good"] and slowed and stopped and
          got[25] is not None and got[25][2] == "Charging" and
          all(v is not None and ntc_ok(v) for v in seen.values()),
          f"{got} at 25 °C {base} "
          f"thermistor {[v and (v[1][4], v[1][5]) for v in seen.values()]}")
    cooling_checks(check, con, panel)
    panel.send("usb 0")


def cooling_checks(check, con, panel):
    """the charger as a thermal cooling device, as Flipper OS 2517 has it: a
    battery-thermal zone on the battery's thermistor, five passive trips a
    degree apart from 40 to 44 °C, each bound to the charger at a state of
    its own, each state a tenth of the battery's maximum charge current
    (3.1 A) off the charger's ICHG; with the charger plugged in"""
    script = ("z=; for x in /sys/class/thermal/thermal_zone*; do "
              "[ \"$(cat $x/type)\" = battery-thermal ] && z=$x; done; "
              "d=; for x in /sys/class/thermal/cooling_device*; do "
              "[ \"$(cat $x/type)\" = bq257xx-charger ] && d=$x; done; "
              "if [ -z \"$z\" ] || [ -z \"$d\" ]; then echo none; else "
              "echo $(cat $z/temp /sys/class/power_supply/bq28z620-0/temp "
              "$d/cur_state $d/max_state); "
              "echo $(for t in $z/trip_point_*_temp; do "
              "echo $(cat $t)/$(cat ${t%_temp}_type); done); "
              "echo $(for c in $z/cdev[0-9]*; do [ -d $c ] && "
              "echo $(cat $c/type)/$(cat ${c}_trip_point); done); "
              "c=/sys/class/power_supply/bq257xx-charger; "
              "echo $(cat $c/constant_charge_current_max $c/current_now); "
              "cat $c/status; fi")
    trips = range(40000, 45000, 1000)

    def read():
        """the zone's temperature and the gauge's (m°C), the cooling state
        and the most, the trips, the cooling devices bound (type/trip), the
        charger's ICHG and current (µA) and status; "none" without them"""
        out = con.run(script, 60) or []
        if out == ["none"]:
            return "none"
        if len(out) != 5:
            return None
        nums, chg = out[0].split(), out[3].split()
        if len(nums) != 4 or len(chg) != 2 or not all(
                x.lstrip("-").isdigit() for x in nums + chg):
            return None
        return dict(temp=int(nums[0]), gauge=int(nums[1]) * 100,
                    cur=int(nums[2]), max=int(nums[3]), trips=out[1].split(),
                    cdevs=out[2].split(), ichg=int(chg[0]), now=int(chg[1]),
                    status=out[4].strip())

    def reached(r):                     # the trips the zone's temperature has
        return sum(r["temp"] >= t for t in trips)       # reached, going up

    def settled(r, celsius):            # the gauge there, the state the
        return (isinstance(r, dict) and         # trips give, ICHG after it
                abs(r["gauge"] - celsius * 1000) <= 200 and
                r["cur"] == reached(r) and
                r["ichg"] == 3100000 * (10 - r["cur"]) // 10)

    r = read()
    if r == "none":
        print("      (no battery-thermal zone, or the charger is no cooling "
              "device: a Flipper OS before 2517)")
        return
    check("the charger as a thermal cooling device (Flipper OS 2517): the "
          "battery-thermal zone reads the battery's thermistor, its five "
          "passive trips (40 to 44 °C) each bound to the charger, which has "
          "ten states; at 25 °C none taken, ICHG the battery's 3.1 A",
          isinstance(r, dict) and abs(r["temp"] - r["gauge"]) <= 1500 and
          r["trips"] == [f"{t}/passive" for t in trips] and
          r["cdevs"] == [f"bq257xx-charger/{i}" for i in range(5)] and
          r["max"] == 10 and r["cur"] == 0 and r["ichg"] == 3100000, str(r))
    seen = {}
    for celsius in (42.5, 25):          # (the zone polls every 30 s, and
        panel.send(f"ambient {celsius}")        # every 5 s past a trip)
        st.until(lambda: settled(read(), celsius), 75, 2)
        seen[celsius] = read()
    a, b = seen[42.5], seen[25]
    got = (f" (the thermistor at {a['temp'] / 1000:.1f} °C: state "
           f"{a['cur']}, ICHG {a['ichg'] / 1e6:.2f} A, "
           f"{a['now'] // 1000} mA into the battery)"
           if isinstance(a, dict) else "")
    check(f"... at 42.5 °C each trip the thermistor has reached takes a tenth "
          f"of 3.1 A off ICHG, the battery still charging{got}; back at "
          f"25 °C none, ICHG 3.1 A again",
          settled(a, 42.5) and reached(a) >= 2 and a["status"] == "Charging"
          and a["now"] > 0 and settled(b, 25) and b["cur"] == 0 and
          b["status"] == "Charging", f"42.5 °C {a}; 25 °C {b}")


PD_OFFER = "5V3A 9V3A 15V3A 20V3A PPS3.3-11V3A PPS3.3-21V3A"
PD_FIXED = "5V3A 9V3A 15V3A 20V2.25A"
PD_CAPS = {"pd3": 15000, "pd4": 12000, "pd5": 9000}  # the sets' sink caps


def pd_checks(check, con, panel, linux):
    """a USB PD charger in the USB-C port (the panel's `usb 3`, usb_pd.c: 60 W,
    PPS up to 21 V) as Flipper OS takes it: the kernel's TCPM asks it, over
    the FUSB302, for its most power (a fixed 20 V at 3 A) and the charger's
    driver takes the contract's current for its input limit; FlipCTL's
    charging policy (2517 on) moves to the programmable supply and steers its
    voltage down to where the charger loses least, the input no longer
    holding the charge back (the battery takes its whole ICHG), and asks
    again every 5 s (the charger hard resets 15 s after the last); at 42.5 °C
    the battery thermal zone's ICHG is what the battery takes, at a voltage
    lowered for it; a charger of fixed supplies alone (45 W) is capped at
    the lowest of them that carries the charge, through the port's
    capability sets; pulled out, the port's set is the full one again"""
    script = "; ".join((
        "t=$(ls -d /sys/class/power_supply/tcpm-source-psy-* | head -1)",
        "c=/sys/class/power_supply/bq257xx-charger",
        "h=; for x in /sys/class/hwmon/hwmon*; do "
        "[ \"$(cat $x/name)\" = iio_hwmon ] && h=$x; done",
        "p=; for x in /sys/class/typec/port*; do [ \"$(tr -d '\\0' "
        "2>/dev/null < $x/device/of_node/connector/label)\" = USB-C1 ] "
        "&& p=$x; done",
        "echo $(cat $t/online $t/voltage_now $t/current_max)",
        "echo $(cat $p/select_usb_power_delivery)",
        "echo $(cat $p-partner/supports_usb_power_delivery 2>/dev/null || "
        "echo none) $(ls $p-partner/usb_power_delivery/source-capabilities "
        "2>/dev/null | grep -c :)",
        "echo $(cat $c/input_current_limit "
        "$c/input_current_regulation_active "
        "$c/input_voltage_regulation_active $c/current_now $c/voltage_now "
        "$c/constant_charge_current_max $h/in1_input $h/curr1_input)",
        "cat $c/status"))

    def read():
        """the contract (TCPM's: online, mV, mA), the port's capability
        set, its partner's PD and source capabilities, the charger's input
        limit and loops, the battery's current, voltage and ICHG, VBUS and
        IBUS as its ADC reads them, its status"""
        out = con.run(script, 60) or []
        if len(out) != 5:
            return None
        tcpm, sets, partner, chg = (x.split() for x in out[:4])
        nums = tcpm + partner[1:] + chg
        if len(tcpm) != 3 or len(partner) != 2 or len(chg) != 8 or \
                not all(x.lstrip("-").isdigit() for x in nums):
            return None
        return dict(online=int(tcpm[0]), mv=int(tcpm[1]) // 1000,
                    ma=int(tcpm[2]) // 1000, pd=partner[0],
                    caps=int(partner[1]),
                    sel=next((s.strip("[]") for s in sets
                              if s.startswith("[")), ""),
                    ilim=int(chg[0]) // 1000, iindpm=int(chg[1]),
                    vindpm=int(chg[2]), ibat=int(chg[3]) // 1000,
                    vbat=int(chg[4]) // 1000, ichg=int(chg[5]) // 1000,
                    vbus=int(chg[6]), ibus=int(chg[7]),
                    status=out[4].strip())

    def said(after, what):              # the charger's `pd` lines since
        return [x for x in panel.pd[after:] if x.startswith(what)]

    def full(r):                        # the battery takes its whole ICHG,
        return (isinstance(r, dict) and r["status"] == "Charging" and   # or
                (abs(r["ibat"] - r["ichg"]) <= r["ichg"] * 3 // 100 or  # its
                 (r["vbat"] >= 8630 and 0 < r["ibat"] < r["ichg"])))    # CV

    def free(r):                        # ... no input loop holds it back
        return isinstance(r, dict) and not r["iindpm"] and not r["vindpm"]

    def steady(r, again):               # the voltage stays where it went
        return (isinstance(r, dict) and isinstance(again, dict) and
                r["online"] == again["online"] == 2 and
                abs(r["vbus"] - again["vbus"]) <= 100)

    def show(r):
        return (f"{r['mv'] / 1000:g} V asked, {r['vbus'] / 1000:.2f} V and "
                f"{r['ibus'] / 1000:.2f} A in, the battery at "
                f"{r['vbat'] / 1000:.2f} V taking {r['ibat'] / 1000:.2f} A "
                f"of {r['ichg'] / 1000:.2f}" if isinstance(r, dict) else
                str(r))

    if not con.run("ls -d /sys/class/power_supply/tcpm-source-psy-* "
                   "2>/dev/null"):
        print("      (no TCPM power supply: the USB-C port's driver is not "
              "there)")
        return
    seen, log0 = len(panel.pd), len(text_of(linux))
    panel.send(f"pd {PD_OFFER}")
    panel.send("usb 3")
    st.until(lambda: said(seen, "contract fixed"), 30, 0.5)
    r = None

    def settled():
        # (TCPM is done with it a moment after the charger's message; on a
        # loaded PC it may have to start PD anew first)
        nonlocal r
        r = read()
        return (isinstance(r, dict) and r["pd"] == "yes" and
                r["caps"] == 6 and r["online"] >= 1 and
                r["ilim"] == 3000 and r["status"] == "Charging")
    taken = st.until(settled, 60, 0.5)
    first = (said(seen, "contract fixed") or [""])[0]
    check("a USB PD charger plugged in (60 W, PPS up to 21 V): TCPM asks it "
          "over the FUSB302 for its most power, a fixed 20 V at 3 A; the "
          "port's partner supports PD, its six supplies listed; the "
          "charger's driver takes the contract's 3 A for its input limit",
          first == "contract fixed 20000 3000" and taken, f"{first!r} {r}")
    policy = st.until(lambda: re.search(r"charging +(Pps|Fixed)",
                                        text_of(linux)[log0:]), 60, 1)
    if not policy:
        print("      (FlipCTL steers no charger: a Flipper OS before 2517)")
    else:
        st.until(lambda: (lambda r: isinstance(r, dict) and
                          r["online"] == 2 and r["mv"] < 15000)(read()),
                 60, 2)
        r, again = read(), None
        for _ in range(12):             # (each step 2 s apart at least)
            time.sleep(10)
            again = read()
            if steady(r, again) and full(again) and free(again):
                break
            r = again
        seen_pps = len(panel.pd)
        time.sleep(16)                  # (the charger waits 15 s for one)
        asked = said(seen_pps, "contract pps")
        # (those of a contract being made on a loaded PC aside)
        resets = [x for x in said(seen, "event hard reset")
                  if "under PPS" in x]
        check(f"FlipCTL's charging policy (2517 on) moves to the "
              f"programmable supply (PPS) and steers its voltage down to "
              f"just above what carries the charge, the battery taking its "
              f"whole ICHG, no input loop holding it back ({show(again)}); "
              f"it asks again every 5 s ({len(asked)} in 16 s), so the "
              f"charger never hard resets",
              steady(r, again) and full(again) and free(again) and
              again["vbus"] >= again["vbat"] + 500 and
              again["mv"] <= 13000 and len(asked) >= 2 and not resets,
              f"{r} {again} {asked} {resets}")
        warm = None
        if con.run("ls /sys/class/thermal/*/type | xargs cat | "
                   "grep -c bq257xx-charger") == ["1"]:
            panel.send("ambient 42.5")
            st.until(lambda: (lambda r: full(r) and r["ichg"] < 3000 and
                              free(r))(read()), 90, 3)
            time.sleep(10)              # (and the voltage after it)
            warm = read()
            panel.send("ambient 25")
            check(f"... at 42.5 °C the battery takes the thermal zone's ICHG "
                  f"({show(warm)}), and FlipCTL lowers the voltage for the "
                  f"less power that takes",
                  full(warm) and free(warm) and warm["ichg"] in
                  (2790, 2480, 2170, 1860, 1550) and
                  isinstance(again, dict) and
                  warm["vbus"] < again["vbus"] - (
                      300 if again["ibat"] >= again["ichg"] * 97 // 100
                      else 0) and
                  warm["vbus"] >= warm["vbat"] + 500, f"{warm} {again}")
        mark = len(panel.pd)
        panel.send(f"pd {PD_FIXED}")

        def since_offer():              # (a PPS contract's last answer
            lines = panel.pd[mark:]     # may come before the offer goes)
            at = next((i for i, x in enumerate(lines)
                       if x == f"offer {PD_FIXED}"), len(lines))
            return [x for x in lines[at:] if x.startswith("contract")]
        st.until(lambda: any(not x.startswith("contract fixed 20000")
                             for x in since_offer()), 150, 2)
        r = read()
        got = since_offer()
        check("... a charger of fixed supplies alone (45 W, its new offer "
              "sent while PPS holds): TCPM takes its 20 V at 2.25 A, and "
              "FlipCTL caps it at the lowest that carries the charge, "
              "through the port's capability set for it, TCPM asking again",
              got[:1] == ["contract fixed 20000 2250"] and
              isinstance(r, dict) and r["online"] == 1 and
              PD_CAPS.get(r["sel"]) == r["mv"] and
              got[-1] == f"contract fixed {r['mv']} 3000", f"{got} {r}")
    panel.send("usb 0")
    st.until(lambda: (lambda r: isinstance(r, dict) and
                      r["online"] == 0)(read()), 30, 1)
    time.sleep(3)                       # (FlipCTL looks every second)
    r = read()
    check("... pulled out: no contract, no partner, the charger on the "
          "battery" + (", and FlipCTL gives the port its full set back "
                       "(pd0)" if policy else ""),
          isinstance(r, dict) and r["online"] == 0 and r["pd"] == "none" and
          r["status"] == "Discharging" and (r["sel"] == "pd0" or
                                            not policy), str(r))
    panel.send(f"pd {PD_OFFER}")


def hdmi_sound_checks(check, con, panel, d):
    """the HDMI monitor's speakers: a tone through the kernel's card for
    them (SAI6, and the transmitter's audio packets), out of the device's
    audio.wav; and, where that card has a jack (build 2531 on: a UCM
    profile of its own), PipeWire's output for it, which is there while the
    monitor is in (and the default one when it came before the speaker's)"""
    wav = d / "audio.wav"
    out = "alsa_output.platform-hdmi-sound.HiFi__HDMI__sink"
    outs = ("pw-dump 2>/dev/null | sed -n 's/.*\"node.name\": "
            "\"\\(alsa_output.platform-hdmi[^\"]*\\)\".*/\\1/p'")

    def played(command):
        at = wav.stat().st_size if wav.exists() else 44
        said = con.run(f"{command} && echo played", 90)
        time.sleep(2)                   # (the last of it, to the file)
        return said, wav_tone(wav, at)

    def heard(said, got, most=2.1):
        return (said or [""])[-1] == "played" and got is not None and \
            1.9 <= got[0] <= most and 594 <= got[1] <= 606
    con.run("sox -n -r 48000 -c 2 -b 16 /tmp/hdmi.wav synth 2 sine 600 vol "
            "0.5", 60)
    said, got = played("aplay -q -D hw:HDMI /tmp/hdmi.wav")
    check("HDMI's sound: the monitor's speakers play a tone (its card on "
          "SAI6): 2 s of 600 Hz", heard(said, got), f"{said} {got}")
    if con.run("amixer -c HDMI controls | grep -c 'HDMI/DP,pcm=0 Jack'",
               30) != ["1"]:
        print("      (its card has no jack: a Flipper OS before 2531)")
        return
    said, got = played(f"timeout 20 pw-play --target {out} /tmp/hdmi.wav")
    panel.s.sendall(b"hdmi 0\n")
    gone = st.until(lambda: con.run(outs, 30) == [], 60, 1)
    panel.s.sendall(b"hdmi 1\n")
    back = st.until(lambda: con.run(outs, 30) == [out], 60, 1)
    check("... PipeWire has an output for it while the monitor is in: the "
          "same tone through it; gone with the monitor, and back",
          # (PipeWire's buffers are short: on a busy PC the sound has gaps)
          heard(said, got, 3) and gone and back,
          f"{said} {got} {gone} {back}")


def copy_card(src, dst):
    subprocess.run(["cp", "--reflink=auto", "--sparse=always", str(src),
                    str(dst)], check=True)


def checks(check, d, out, first_boot, off, net):
    boot_s = 1200 if first_boot else 600
    linux, qlog, mcu = d / "linux.log", d / "qemu.log", d / "mcu.log"
    t0 = st.pace()

    panel = st.Panel(d / "panel.sock")
    check("the RK3576 starts when the MCU switches its rail on",
          wait_text(qlog, r"the RK3576 starts", 20) and
          st.until(lambda: True in panel.rk3576, 5),
          text_of(qlog)[-200:])
    check("the kernel boots on the Flipper One's device tree",
          wait_text(linux, r"Machine model: Flipper One", 60))
    check(f"... with all of the DRAM past TF-A's 2 MiB ({MEMORY_GB} GiB)",
          wait_text(linux, dram_range(), 30))
    check("the MCU sees the kernel's driver (CPU state 2)",
          st.wait_log(d, r"CPU State: 2", 120))
    before = panel.screen()
    if not check("Flipper OS reaches its login",
                 wait_text(linux, r"login:", boot_s)):
        return None                     # (nothing after it can pass)
    # a slow PC (its clock down; what it is busy with, st.pace() has) stretches
    # the waits from here on as much as it stretched this boot (200 s at most,
    # from the kept card, on a fast one): the check is of what works, not of
    # how fast
    took = st.pace() - t0
    slow = max(1.0, took / (400 if first_boot else 200))
    if slow > 1:
        print(f"      (a slow PC: the boot took {took:.0f} s, and the waits "
              f"from here on are {slow:.1f} times as long)", flush=True)
    check("the MCU sees user space (CPU state 3)",
          st.wait_log(d, r"CPU State: 3", 300 * slow))
    check("FlipCTL draws on the Flipper's screen",
          wait_text(linux, r"first frame on the panel", 300 * slow) and
          st.until(lambda: panel.screen() != before, 30))
    time.sleep(5)
    panel.save(out / "flipctl.png")
    shown = panel.screen()
    panel.tap("view")
    check("a key reaches FlipCTL (View: its menu)",
          st.until(lambda: panel.screen() != shown, 30))
    time.sleep(2)
    panel.save(out / "flipctl-menu.png")
    panel.tap("view")

    con = Console(d / "linux.sock")
    check("its console answers", con.ready(60 * slow))
    up0 = guest_uptime(con)             # (its clock's rate: before the reboot)
    vsys = con.run("cat /sys/bus/i2c/devices/2-0045/hwmon/hwmon*/in1_input")
    check("Linux reads VSYS on the main bus (the INA219)",
          bool(vsys) and vsys[-1].strip().isdigit() and
          7800 < int(vsys[-1]) < 8200, str(vsys))
    n = con.run("grep -l ina4230 /sys/class/hwmon/hwmon*/name | wc -l")
    check("... and its five INA4230s", n is not None and n[-1:] == ["5"],
          str(n))
    # as a real one reads (the sbc-bench run of a rev. F0B0C1): its cores'
    # revisions, its OTP's first bytes, the PMIC's rails where its tree sets
    # no voltage, and the power monitors on them
    midr = con.run("cat /sys/devices/system/cpu/cpu[04]/regs/identification/"
                   "midr_el1")
    check("its cores as the RK3576's: the A53s r0p4, the A72s r1p0",
          midr == ["0x00000000410fd034", "0x00000000411fd080"], str(midr))
    otp = con.run("od -An -tx1 -N10 /sys/bus/nvmem/devices/rockchip-otp0/"
                  "nvmem")
    check("its OTP starts as a real RK3576's: RK, 3576, 22 00 ff 00 01 01",
          bool(otp) and otp[-1].split() == "52 4b 35 76 22 00 ff 00 01 01"
                                            .split(), str(otp))
    regs = con.run("cd /sys/class/regulator; for r in regulator.*; do "
                   "case $(cat $r/name) in vdd_logic_s0|vdd_ddr_s0|"
                   "vddq_ddr_s0|vdd2_ddr_s3|vdd_npu_s0) echo $(cat $r/name "
                   "$r/microvolts $r/state);; esac; done | sort")
    check("the PMIC's rails as a real one's at power-on (logic 750 mV, DDR "
          "850, VDDQ and VDD2 750, the NPU's 750 and off)",
          regs == ["vdd2_ddr_s3 750000 enabled", "vdd_ddr_s0 850000 enabled",
                   "vdd_logic_s0 750000 enabled",
                   "vdd_npu_s0 750000 disabled",
                   "vddq_ddr_s0 750000 enabled"], str(regs))
    # (the big cores' regulator read before and after their monitor, as
    # cpufreq may move it between)
    mon = con.run("m() { cat /sys/bus/i2c/devices/2-00$1/hwmon/hwmon*/$2; }; "
                  "b=$(grep -l '^vdd_cpu_big_s0$' /sys/class/regulator/*/"
                  "name); b=${b%/name}/microvolts; "
                  "echo $(m 41 in1_input) $(m 41 in3_input) "
                  "$(m 41 curr4_input) $(m 40 curr3_input) $(cat $b) "
                  "$(m 43 in0_input) $(cat $b)")
    w = [int(x) for x in mon[-1].split()
         if x.lstrip("-").isdigit()] if mon else []
    check("... and its power monitors on them: the NPU's rail off (0 V), "
          "the logic's at 758 mV and its current negative, as on the device "
          "(its shunt the other way round), DDR's -250 mA, the big cores' "
          "rail at their regulator's voltage",
          len(w) == 7 and w[0] == 0 and abs(w[1] - 758) <= 2 and w[2] < 0
          and abs(w[3] + 250) <= 5 and
          min(abs(w[5] - w[4] // 1000), abs(w[5] - w[6] // 1000)) <= 2,
          str(mon))
    root = con.run("findmnt -no SOURCE /")
    check("its root is the microSD card",
          bool(root) and "mmcblk0" in root[-1], str(root))
    # ... a UHS-I card, as a real one's runs: switched to 1.8 V (CMD11),
    # SDR104, tuned (the RK3576's own phases), its I/O rail, the RK806's
    # PLDO5, at 1.8 V on its power monitor (QEMU patch 0031)
    uhs = con.run("sudo cat /sys/kernel/debug/mmc0/ios | grep -E "
                  "'^(timing spec|signal voltage)'; cat /sys/bus/i2c/devices/"
                  "2-0046/hwmon/hwmon*/in1_input", 60) or []
    check("... at UHS-I's SDR104 and 1.8 V, as a real one's card runs: "
          "its I/O rail (vccio_3v3_sd_s0) at 1.8 V",
          len(uhs) == 3 and "sd uhs SDR104" in uhs[0] and
          "1.80 V" in uhs[1] and uhs[2].strip().isdigit() and
          abs(int(uhs[2]) - 1800) <= 2, str(uhs))
    # its UFS: by LUN (the disks' names follow the SCSI scan), its 512-byte
    # sectors and its unit descriptor's boot LU; the device's bBootEnable,
    # and its bBootLunEn. As its maker ships it (run --ufs-factory): one LU,
    # all of it, its boot feature off
    hc = "/sys/bus/platform/devices/2a2d0000.ufshc"
    lus = ("for d in /sys/block/sd*; do echo $(basename "
           "$(readlink -f $d/device) | cut -d: -f4) $(cat $d/size) "
           "$(cat $d/device/unit_descriptor/boot_lun_id); done | sort; "
           f"cat {hc}/device_descriptor/boot_enable "
           f"{hc}/attributes/boot_lun_enabled")
    ufs = con.run(lus)
    check("its UFS as its maker ships it (run --ufs-factory): one LU, all of "
          f"it ({UFS_GB}.0 GB), its boot feature off",
          [u.strip() for u in ufs or []] == [f"0 {ufs_aus() * 8192} 0x00",
                                             "0x00", "0x00000000"], str(ufs))
    # ... provisioned as the Flipper OS installer does it (its "Reprovision
    # UFS", scripts/ufs_provision.py sent in): the configuration descriptor
    # written, bBootLunEn A, fDeviceInit (the device applies it), the data
    # LUs rescanned
    blob = base64.b64encode((ROOT / "scripts" / "ufs_provision.py")
                            .read_bytes()).decode()
    con.run("rm -f /tmp/ufs.b64", 30)
    for k in range(0, len(blob), 2000):
        con.run(f"echo {blob[k:k + 2000]} >> /tmp/ufs.b64", 30)
    prov = con.run("base64 -d /tmp/ufs.b64 > /tmp/ufs_provision.py && sudo "
                   f"python3 /tmp/ufs_provision.py provision {ufs_scheme()} 1 "
                   "&& sudo udevadm settle", 120)
    ufs = con.run(lus)
    lu0 = (ufs_aus() - 40) * 8192               # (512-byte sectors)
    want = [f"0 {lu0} 0x00", "1 32768 0x01", "2 32768 0x02",
            "3 262144 0x00", "0x01", "0x00000001"]
    check("... provisioned as the installer does it, to its scheme: LU 0 "
          f"({lu0 * 512 / 1e9:.1f} GB), boot LUs A and B (16 MiB), recovery "
          "(128 MiB); its boot feature on, boot LU A enabled",
          prov == ["provisioned"] and
          [u.strip() for u in ufs or []] == want, f"{prov} {ufs}")
    # PCIe0: the NVMe in the M.2 slot (`run --nvme`), behind the root port,
    # a 256 GB disk; 4 MiB through it and back (its DMA, its MSI-X)
    dev = "/sys/bus/pci/devices/0000:01:00.0"
    nvme = con.run(f"cat {dev}/vendor {dev}/device /sys/block/nvme0n1/size")
    check("PCIe0: an NVMe in the M.2 slot (1b36:0010), a 256 GB disk",
          nvme == ["0x1b36", "0x0010", "500000000"], str(nvme))
    rw = con.run("sudo dd if=/dev/urandom of=/tmp/r bs=1M count=4 "
                 "2>/dev/null && sudo dd if=/tmp/r of=/dev/nvme0n1 bs=1M "
                 "oflag=direct 2>/dev/null && sudo dd if=/dev/nvme0n1 "
                 "of=/tmp/r2 bs=1M count=4 iflag=direct 2>/dev/null && "
                 "cmp /tmp/r /tmp/r2 && echo same", 120)
    check("... and 4 MiB written to it read back the same", rw == ["same"],
          str(rw))
    # the HDMI port, a monitor in it from the start (`run --hdmi`): Linux
    # reads its EDID and lights it at 1280x720, its framebuffer the RK3576
    # display's (rockchipdrmfb: fb1 while the Flipper's screen had fb0, fb0
    # since its driver left fbdev to HDMI and DP) with the console on it;
    # its picture, QEMU's console, is not black; pulled out and plugged in
    # again. (OS-09: build 2505's boot entries still map the console to
    # fb1, which is gone; it is mapped to the HDMI's here, FBIOPUT_CON2FBMAP)
    hdmi = "/sys/class/drm/card1-HDMI-A-1"
    fbs = con.run("for f in /sys/class/graphics/fb*; do echo ${f##*/} "
                  "$(cat $f/name); done") or []
    fb = next((x.split()[0] for x in fbs if x.endswith(" rockchipdrmfb")),
              "fb?")
    con.run("sudo python3 -c \"import fcntl, os, struct; "
            f"fd = os.open('/dev/{fb}', os.O_RDWR); "
            "[fcntl.ioctl(fd, 0x4610, struct.pack('II', c, "
            f"{fb[2:] if fb[2:].isdigit() else 0})) for c in range(1, 7)]\"",
            30)
    seen = con.run(f"cat {hdmi}/status; head -1 {hdmi}/modes; cat "
                   f"/sys/class/graphics/{fb}/virtual_size")
    check(f"HDMI: a monitor, at 1280x720, the RK3576 display's framebuffer "
          f"({fb}) with the console on it",
          seen == ["connected", "1280x720", "1280,720"], f"{fbs} {seen}")
    subprocess.run([sys.executable, str(st.LAUNCHER), "shot", "-n", d.name,
                    "--hdmi", str(out / "hdmi.png")], stdout=subprocess.DEVNULL)
    size, lit = png_lit(out / "hdmi.png")
    check("... and its picture is the console's (1280x720, not black)",
          size == (1280, 720) and lit > 0.001, f"{size} {lit:.4f}")
    # a compositor's 10-bit framebuffer (AR30, KWin's): four bands from a
    # DRM client (scripts/drm_bands.py, sent in over the console), as drawn
    blob = base64.b64encode((ROOT / "scripts" / "drm_bands.py")
                            .read_bytes()).decode()
    con.run("rm -f /tmp/drm.b64", 30)
    for k in range(0, len(blob), 2000):
        con.run(f"echo {blob[k:k + 2000]} >> /tmp/drm.b64", 30)
    con.send("base64 -d /tmp/drm.b64 > /tmp/drm_bands.py && sudo python3 "
             f"/tmp/drm_bands.py AR30 {round(15 * slow)} > /tmp/drm.out 2>&1 &")
    shown = st.until(lambda: (con.run("cat /tmp/drm.out", 30) or [""])[0]
                     .startswith("shown: AR30"), 30 * slow, 1)
    time.sleep(2)
    subprocess.run([sys.executable, str(st.LAUNCHER), "shot", "-n", d.name,
                    "--hdmi", str(out / "hdmi-ar30.png")],
                   stdout=subprocess.DEVNULL)
    bands = png_pixels(out / "hdmi-ar30.png", [(160, 360), (480, 360),
                                                (800, 360), (1120, 360)])
    check("... and a compositor's 10-bit framebuffer (AR30): its red, green, "
          "blue and grey bands, as drawn",
          shown and bands == [(255, 0, 0), (0, 255, 0), (0, 0, 255),
                              (128, 128, 128)],
          f"{bands} {con.run('cat /tmp/drm.out', 30)}")
    st.until(lambda: not con.run("pgrep -f drm_bands.py", 30), 30 * slow, 1)
    panel.s.sendall(b"hdmi 0\n")
    gone = st.until(lambda: con.run(f"cat {hdmi}/status") ==
                    ["disconnected"], 60 * slow, 2)
    panel.s.sendall(b"hdmi 1\n")
    back = st.until(lambda: con.run(f"cat {hdmi}/status") == ["connected"],
                    60 * slow, 2)
    check("... pulled out, and plugged in again: Linux sees both",
          gone and back, f"{gone} {back}")
    usb = con.run("cat /sys/class/usb_role/23000000.usb-role-switch/role; "
                  "ls /sys/class/udc /sys/class/typec | paste -sd' '; "
                  "lsusb | grep -c 'root hub'")
    check("USB: USB0 (the USB-C port's) in its device role, with its UDC and "
          "Type-C port; USB1's root hubs",
          bool(usb) and len(usb) == 3 and usb[0].strip() == "device" and
          "23000000.usb" in usb[1] and "port0" in usb[1] and
          usb[2].strip() == "2", str(usb))
    bat = con.run("cat /sys/class/power_supply/bq28z620-0/capacity "
                  "/sys/class/power_supply/bq28z620-0/status")
    check("... so the charger and battery come up: Linux reads the gauge",
          bool(bat) and len(bat) == 2 and bat[0].strip().isdigit() and
          70 <= int(bat[0]) <= 90, str(bat))
    charger_checks(check, con, panel)
    # (the PD charger's after: its charge is the faster, and the warm range's
    # lower charge voltage would find the battery full then)
    pd_checks(check, con, panel, linux)

    # the MT7921's Bluetooth: on USB1 while its rfkill is unblocked (Flipper
    # OS unblocks it at boot), its patch loaded through MediaTek's WMT
    bt = con.run("lsusb -d 0e8d:7961 | wc -l; ls /sys/class/bluetooth; "
                 "sudo dmesg -t | grep -c 'Loading BT firmware: "
                 "mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin'", 60)
    loads = int(bt[2]) if bt and len(bt) == 3 and bt[2].isdigit() else 0
    check("Bluetooth: the MT7921 on USB1 (0e8d:7961), its firmware loaded "
          "(BT_RAM_CODE_MT7961_1_2), hci0",
          bt is not None and bt[:2] == ["1", "hci0"] and loads >= 1, str(bt))
    # the board's USB hub on USB1 (a CoreChips SL6341): its USB 2.0 hub on
    # the USB 2 root port, its SuperSpeed hub on the USB 3 one, each the
    # device tree's node (hub@1, hub@2), the onboard hub driver's; the
    # MT7921 on the SuperSpeed hub's port 1, at SuperSpeed, its node device@1
    hubs = con.run("for d in /sys/bus/usb/devices/*-*; do "
                   "[ -f $d/idVendor ] || continue; "
                   "n=$(readlink -f $d/of_node); "
                   "v=$(readlink -f $d/driver); "
                   "echo ${d##*/} $(cat $d/idVendor):$(cat $d/idProduct) "
                   "$(cat $d/speed) ${n##*/} ${v##*/}; done | "
                   "grep -E ' (3431|0e8d):'", 60) or []
    rows = [line.split() for line in hubs]
    got = sorted(" ".join(r[1:]) for r in rows)
    at = {r[1]: r[0] for r in rows if len(r) > 1}
    check("USB1's hub: its USB 2.0 hub (3431:6241) and its SuperSpeed hub "
          "(3431:6341), the device tree's, the onboard hub driver's; the "
          "MT7921 behind the SuperSpeed one at 5 Gb/s",
          got == ["0e8d:7961 5000 device@1 usb",
                  "3431:6241 480 hub@1 onboard-usb-dev",
                  "3431:6341 5000 hub@2 onboard-usb-dev"] and
          at.get("0e8d:7961") == at.get("3431:6341", "?") + ".1",
          " / ".join(hubs))
    upper_ports_checks(check, con, d)
    show = con.run("timeout 20 bluetoothctl show", 60) or []
    check("... BlueZ's controller, powered (MediaTek's, Bluetooth 5.2)",
          any("Controller 00:0C:E7:46:4F:01" in x for x in show) and
          any("Powered: yes" in x for x in show) and
          any("Manufacturer: 0x0046" in x for x in show),
          " / ".join(show[:4]))
    # OS-10: build 2505's WirePlumber starts its Bluetooth monitor only
    # while the user has an active session on a seat, and none has since
    # FlipCTL runs outside a login session: BlueZ gets no A2DP endpoints and
    # nothing connects to the speaker. When it has none, seat monitoring is
    # turned off for the user, as one would on the device, and WirePlumber
    # restarted (the setting's file removed after the speaker's checks)
    wp_conf = "~/.config/wireplumber/wireplumber.conf.d/90-no-seat.conf"
    seatless = con.run("timeout 20 bluetoothctl show | grep -c "
                       "'Audio Source'", 60) != ["1"]
    if seatless:
        con.run(f"mkdir -p {wp_conf.rsplit('/', 1)[0]}; printf "
                "'wireplumber.profiles = {\\n  main = {\\n    "
                "monitor.bluez.seat-monitoring = disabled\\n  }\\n}\\n' > "
                f"{wp_conf}; systemctl --user restart wireplumber; for i in "
                "$(seq 30); do timeout 10 bluetoothctl show | grep -q "
                "'Audio Source' && break; sleep 1; done", 120)
    scan = con.run("timeout 30 bluetoothctl --timeout 10 scan on", 60) or []
    found = sorted(x[x.index("Device"):] for x in scan if "[NEW] Device" in x)
    check("... a scan (inquiry and LE) finds the beacon and the sensor near "
          "it (LE) and the speaker (BR/EDR), nothing else",
          any("Discovery started" in x for x in scan) and found == [
              "Device C0:FE:46:4F:42:01 FlipperOneEmu Beacon",
              "Device C0:FE:46:4F:42:02 FlipperOneEmu Sensor",
              "Device C0:FE:46:4F:42:03 FlipperOneEmu Speaker"],
          " / ".join(found or scan[-3:]))
    sensor = con.run("A=C0:FE:46:4F:42:02; timeout 40 bluetoothctl connect $A "
                     ">/dev/null 2>&1; for i in $(seq 40); do bluetoothctl info "
                     "$A | grep -q 'Device Information' && break; sleep 0.5; "
                     "done; bluetoothctl info $A | grep -c UUID; bluetoothctl "
                     "info $A | grep -o 'Battery Percentage: 0x57'; timeout 20 "
                     "bluetoothctl disconnect $A >/dev/null 2>&1; echo $?",
                     150) or []
    check("... it connects to the sensor: its GATT services found (five), "
          "its battery read (87 %), and disconnects",
          sensor == ["5", "Battery Percentage: 0x57", "0"], str(sensor))
    # the speaker: SSP's pairing, Just Works (it has no input or output, so
    # the kernel accepts it without an agent), then SDP: its A2DP sink.
    # (BlueZ forgets a device 30 s after the scan that found it, which on a
    # loaded PC the sensor's step alone takes: one more scan then)
    speaker = con.run("A=C0:FE:46:4F:42:03; for i in 1 2 3; do P=$(timeout 40 "
                      "bluetoothctl pair $A 2>&1); case \"$P\" in *'not "
                      "available'*) timeout 30 bluetoothctl --timeout 10 scan "
                      "on >/dev/null 2>&1;; *) break;; esac; done; echo \"$P\" "
                      "| grep -c 'Pairing successful'; bluetoothctl info "
                      "$A | grep -E 'Paired:|LegacyPairing:|Audio Sink' | "
                      "xargs", 300) or []
    check("... and pairs with the speaker: SSP (no PIN), its A2DP sink found "
          "by SDP",
          len(speaker) == 2 and speaker[0] == "1" and
          "Paired: yes" in speaker[1] and "LegacyPairing: no" in speaker[1] and
          "Audio Sink" in speaker[1], str(speaker))
    # ... and plays to it: A2DP (AVDTP, SBC), PipeWire's Bluetooth sink a
    # 440 Hz tone for 4 s, the speaker's stream to `run --speaker`'s file;
    # 2 s in, the sink's volume set to 0.4: PipeWire hands it to the speaker
    # (AVRCP's absolute volume: BlueZ's SetAbsoluteVolume, 51 of 127), which
    # the transport reads back and the speaker logs
    play = con.run("A=C0:FE:46:4F:42:03; timeout 40 bluetoothctl connect $A "
                   "2>&1 | grep -c 'Connection successful'; for i in "
                   "$(seq 20); do N=$(pw-cli ls Node 2>/dev/null | grep -o "
                   "'bluez_output[^\"]*' | head -1); [ -n \"$N\" ] && break; "
                   "sleep 1; done; echo $N; I=$(pw-cli ls Node 2>/dev/null | "
                   "awk '/^[[:space:]]*id /{i=$2} /bluez_output/{print i; "
                   "exit}' | tr -d ,); sox -n /tmp/t440.wav synth 4 sine 440 "
                   "vol 0.5; (timeout 30 pw-play --target \"$N\" "
                   "/tmp/t440.wav & P=$!; sleep 2; wpctl set-volume $I 0.4 "
                   ">/dev/null 2>&1; wait $P); echo $?; T=$(busctl --system "
                   "tree org.bluez "
                   "2>/dev/null | grep -o '/org/bluez/hci0/dev_C0_FE_46_4F_42_"
                   "03/sep[0-9]*/fd[0-9]*' | head -1); busctl --system "
                   "get-property org.bluez $T org.bluez.MediaTransport1 Volume; "
                   "sleep 2; timeout 20 bluetoothctl disconnect $A >/dev/null "
                   "2>&1; timeout 20 bluetoothctl remove $A >/dev/null 2>&1; "
                   "echo $?", 200) or []
    if seatless:
        con.run(f"rm -f {wp_conf}", 30)
    tone = sbc_tone(d / "speaker.sbc")
    check("... and plays to it (A2DP, SBC): PipeWire's Bluetooth sink, a "
          "440 Hz tone, the speaker's stream decoded; then removed" +
          (" (OS-10: WirePlumber's seat monitoring off)" if seatless else ""),
          play[:3] == ["1", "bluez_output.C0_FE_46_4F_42_03.1", "0"] and
          play[-1:] == ["0"] and tone is not None and
          abs(tone[0] - 440) < 5 and tone[1] > 2.5, f"{play} {tone}")
    check("... its volume set from PipeWire while it plays: AVRCP's absolute "
          "volume (51 of 127), the speaker's own",
          play[3:4] == ["q 51"] and "the speaker's volume: 51 of 127" in
          text_of(d / "qemu.log"), f"{play[3:4]}")
    # its Wi-Fi: mt7921u on interface 3 of the same chip, its firmware
    # running; NetworkManager's; a scan that finds nothing (no radio). (No
    # network saved: a kept card is the first run's after its checks, which
    # forget what they join, but one kept before they did remembers them)
    wifi = con.run("nmcli -t -f UUID,TYPE connection show | awk -F: "
                   "'$2 == \"802-11-wireless\" {print $1}' | xargs -r sudo "
                   "nmcli connection delete >/dev/null 2>&1; sleep 2; "
                   "W=$(ls /sys/class/ieee80211/phy0/device/net/ | head -1); "
                   "echo $W; sudo dmesg -t | grep -c 'WM Firmware Version'; "
                   "nmcli -t -f DEVICE,TYPE,STATE dev | grep \"^$W:\"; "
                   "for i in 1 2 3 4 5; do out=$(sudo timeout 60 iw dev $W "
                   "scan 2>/dev/null) && break; sleep 3; done; "  # (busy with
                   # NetworkManager's own: tried again, its error not shown)
                   "echo \"scan $? $(echo -n \"$out\" | grep -c '^BSS')\"",
                   150) or []
    check("Wi-Fi: the MT7921's (mt7921u), its firmware running, its interface "
          "named by its MAC (wlx000ce7464f02)",
          wifi[:1] == ["wlx000ce7464f02"] and len(wifi) == 4 and
          wifi[1].isdigit() and int(wifi[1]) >= 1, str(wifi))
    check("... NetworkManager's, disconnected",
          len(wifi) == 4 and wifi[2] == "wlx000ce7464f02:wifi:disconnected",
          str(wifi))
    if not net:
        check("... a scan completes, and finds nothing (no radio)",
              wifi[-1:] == ["scan 0 0"], str(wifi))
    else:
        # --wifi: an access point near it (an open network), its uplink
        # through passt
        check("... a scan finds the access point near it, its four "
              "networks (two on 2.4 GHz, two on 5 GHz) (run --wifi)",
              wifi[-1:] == ["scan 0 4"], str(wifi))
        led = panel.leds[1:2]                   # (the Wi-Fi LED, off)
        join = con.run("W=$(ls /sys/class/ieee80211/phy0/device/net/ | head "
                       "-1); sudo timeout 90 nmcli dev wifi connect "
                       "FlipperOneEmu ifname $W >/dev/null 2>&1; echo $?; "
                       "sleep 3; ip -4 -br addr show $W | awk '{print $3}'; "
                       "G=$(ip route | awk '/^default/ && /wl/ {print $3; "
                       "exit}'); ping -c 2 -W 2 -I $W $G >/dev/null 2>&1; "
                       "echo ping $?; sudo iw dev $W link | grep -E "
                       "'SSID|signal|rx bitrate' | xargs", 150) or []
        check("... NetworkManager joins it (FlipperOneEmu, -42 dBm, 802.11n: "
              "its data at MCS 15): an address by DHCP, and the gateway "
              "answers (passt)",
              len(join) == 4 and join[0] == "0" and "/" in join[1] and
              join[2] == "ping 0" and "SSID: FlipperOneEmu" in join[3] and
              "signal: -42 dBm" in join[3] and
              "rx bitrate: 144.4 MBit/s MCS 15 short GI" in join[3],
              str(join))
        check("... and Flipper OS lights the Wi-Fi LED (the MCU's chain)",
              led == ["000000"] and st.until(
                  lambda: panel.leds[1:2] not in ([], ["000000"]), 15),
              f"{led} -> {panel.leds[1:2]}")
        wpa = con.run("W=$(ls /sys/class/ieee80211/phy0/device/net/ | head "
                      "-1); sudo timeout 90 nmcli dev wifi connect "
                      "FlipperOneEmu-WPA2 password flipperone ifname $W "
                      ">/dev/null 2>&1; echo $?; sleep 3; G=$(ip route | awk "
                      "'/^default/ && /wl/ {print $3; exit}'); ping -c 2 -W 2 "
                      "-I $W $G >/dev/null 2>&1; echo ping $?; sudo iw dev $W "
                      "link | grep SSID | xargs", 150) or []
        check("... and its WPA2 one (FlipperOneEmu-WPA2: the 4-way "
              "handshake), the gateway answering through it",
              wpa == ["0", "ping 0", "SSID: FlipperOneEmu-WPA2"], str(wpa))
        five = con.run("W=$(ls /sys/class/ieee80211/phy0/device/net/ | head "
                       "-1); sudo timeout 90 nmcli dev wifi connect "
                       "FlipperOneEmu-5G ifname $W >/dev/null 2>&1; echo $?; "
                       "sleep 3; G=$(ip route | awk '/^default/ && /wl/ "
                       "{print $3; exit}'); ping -c 2 -W 2 -I $W $G "
                       ">/dev/null 2>&1; echo ping $?; sudo iw dev $W link | "
                       "grep -E 'SSID|freq|bitrate' | xargs", 150) or []
        he = "1200.9 MBit/s 80MHz HE-MCS 11 HE-NSS 2 HE-GI 0 HE-DCM 0"
        check("... and its 5 GHz one (FlipperOneEmu-5G, 802.11ax: 80 MHz, "
              "HE-MCS 11 both ways, 1200.9 Mbit/s), the gateway answering "
              "through it",
              len(five) == 3 and five[:2] == ["0", "ping 0"] and
              "SSID: FlipperOneEmu-5G" in five[2] and
              "freq: 5180" in five[2] and f"rx bitrate: {he}" in five[2] and
              f"tx bitrate: {he}" in five[2], str(five))
        wpa3 = con.run("W=$(ls /sys/class/ieee80211/phy0/device/net/ | head "
                       "-1); sudo timeout 90 nmcli dev wifi connect "
                       "FlipperOneEmu-WPA3 password flipperone ifname $W "
                       ">/dev/null 2>&1; echo $?; sleep 3; G=$(ip route | awk "
                       "'/^default/ && /wl/ {print $3; exit}'); ping -c 2 -W 2 "
                       "-I $W $G >/dev/null 2>&1; echo ping $?; sudo iw dev $W "
                       "link | grep SSID | xargs; sudo iw dev $W station dump "
                       "| grep -o 'MFP:.*' | xargs; nmcli -g "
                       "802-11-wireless-security.key-mgmt connection show "
                       "FlipperOneEmu-WPA3", 150) or []
        check("... and its WPA3 one (FlipperOneEmu-WPA3: SAE, management "
              "frames protected), the gateway answering through it",
              wpa3 == ["0", "ping 0", "SSID: FlipperOneEmu-WPA3",
                       "MFP: yes", "sae"], str(wpa3))
        # (a wrong passphrase: SAE's confirm refused, status 15)
        wrong = con.run("W=$(ls /sys/class/ieee80211/phy0/device/net/ | head "
                        "-1); sudo nmcli connection delete FlipperOneEmu-WPA3 "
                        ">/dev/null 2>&1; sudo nmcli dev wifi rescan "
                        ">/dev/null 2>&1; sleep 6; sudo timeout 90 nmcli dev "
                        "wifi connect FlipperOneEmu-WPA3 password wrongpassword "
                        "ifname $W >/dev/null 2>&1; echo $?; sudo dmesg -t | "
                        "grep -c 'denied authentication (status 15)'; sudo "
                        "nmcli connection delete FlipperOneEmu-WPA3 >/dev/null "
                        "2>&1", 200) or []
        check("... where a wrong passphrase fails (SAE's confirm refused)",
              len(wrong) == 2 and wrong[0] != "0" and wrong[1].isdigit() and
              int(wrong[1]) >= 1, str(wrong))
        # monitor mode for the Wi-Fi Scanner app, as FlipCTL's wifi-monitor
        # claim makes it (FCS failures, control frames, other BSSs; the RX
        # filter through mt76's debugfs), but on an interface of its own,
        # mon0: OS-11, a monitor made of NetworkManager's interface keeps
        # the channel that was last connected on, and mac80211 drops what
        # it hears on any other (here, after the joins above, all of channel
        # 6). On channel 6, what it hears read off a packet socket, as the
        # app does (scripts/wifi_sniff.py, sent in over the console). The RX
        # filter still drops unicast between other stations (DROP_OTHER_UC,
        # a scan's): the networks' beacons only, and group frames. Cleared,
        # as the claim does: the clients at their work (the laptop joins 15 s
        # after the monitor comes up, so it goes down and up again just
        # before, and is asleep a second later; listened to until both are
        # heard, on a loaded PC in its next round, two minutes on, or some
        # time after they were on the air; each client probes every 10 s).
        # Then 5 GHz at 80 MHz; mon0 gone, the sniffer off, and the
        # interface NetworkManager's again, the networks joined forgotten
        # (for a card kept after this run)
        blob = base64.b64encode((ROOT / "scripts" / "wifi_sniff.py")
                                .read_bytes()).decode()
        con.run("rm -f /tmp/sniff.b64", 30)
        for k in range(0, len(blob), 2000):
            con.run(f"echo {blob[k:k + 2000]} >> /tmp/sniff.b64", 30)
        w, dbg = "wlx000ce7464f02", "/sys/kernel/debug/ieee80211/phy0/mt76"
        ap = "02:0c:e7:46:4f:a"
        phone, laptop, speaker, tablet = (f"0a:46:4f:45:00:0{i}"
                                          for i in range(1, 5))
        mark = len(text_of(qlog))
        mon = con.run(
            f"base64 -d /tmp/sniff.b64 > /tmp/wifi_sniff.py; sudo nmcli dev "
            f"set {w} managed no; sudo ip link set {w} down; sudo iw phy phy0 "
            f"interface add mon0 type monitor flags fcsfail control "
            f"otherbss; sudo ip link set mon0 up; sudo iw dev mon0 set "
            f"channel 6; iw dev mon0 info | grep -o 'type monitor'; echo "
            f"$((0x820e5000)) | sudo tee {dbg}/regidx >/dev/null; echo $(( "
            f"$(sudo cat {dbg}/regval) >> 18 & 1 )); sudo python3 "
            f"/tmp/wifi_sniff.py mon0 2", 60) or []
        first = sniffed(mon[2:])
        check("... in monitor mode, as FlipCTL's wifi-monitor claim makes it "
              "but on an interface of its own (OS-11; channel 6), the RX "
              "filter dropping other stations' unicast (DROP_OTHER_UC, a "
              "scan's): its two networks' beacons, about ten a second each, "
              "and no unicast data",
              mon[:2] == ["type monitor", "1"] and
              wait_text(qlog, r"mt7921: the sniffer on, on channel 6", 5,
                        mark) and
              first["bss"].get(ap + "0") == "FlipperOneEmu" and
              first["bss"].get(ap + "1") == "FlipperOneEmu-WPA2" and
              all(14 <= first["beacons"].get(ap + x, 0) <= 26 for x in "01")
              and not [a for a in first["to"] if not int(a[:2], 16) & 1],
              str(mon[:14]))
        out = con.run(f"sudo ip link set mon0 down; sudo ip link set mon0 up; "
                      f"sudo iw dev mon0 set channel 6; v=$(sudo cat "
                      f"{dbg}/regval); echo $((v & ~0x40000)) | sudo tee "
                      f"{dbg}/regval >/dev/null; sudo python3 "
                      f"/tmp/wifi_sniff.py mon0 15 {laptop} assoc,asleep "
                      "140", 200) or []
        air, got = sniffed(out), {}
        for a, v in ((ap + "0", -42), (phone, -55), (laptop, -63),
                     (speaker, -71)):
            got[a] = air["signal"].get(a)
        check("... cleared through mt76's debugfs, as the claim does: the "
              "clients at their work, each at its signal (the AP's -42 dBm): "
              "the phone's video (-55: the AP's bursts, its Block Acks, HT), "
              "the speaker's music (-71: protected, some sent again), the "
              "laptop (-63) joining (authentication, association) and asleep "
              "between pages",
              air["to"].get(phone, 0) >= 100 and
              air["from"].get((phone, "ba"), 0) >= 20 and
              air["from"].get((ap + "1", "protected"), 0) >= 100 and
              air["from"].get((ap + "1", "retry"), 0) >= 5 and
              air["from"].get((laptop, "auth"), 0) == 1 and
              air["from"].get((laptop, "assoc"), 0) == 1 and
              air["from"].get((laptop, "asleep"), 0) >= 1 and
              air["rate"].get("ht", 0) >= 100 and
              all(v is not None and abs(v - want) <= 2 for v, want in
                  zip(got.values(), (-42, -55, -63, -71))), str(out[:40]))
        check("... and what each is, from its probes' and association "
              "request's WPS element: FlipperOneEmu Phone, Laptop, Speaker",
              [air["name"].get(a) for a in (phone, laptop, speaker)] ==
              ["FlipperOneEmu Phone", "FlipperOneEmu Laptop",
               "FlipperOneEmu Speaker"], str(air["name"]))
        out = con.run("sudo iw dev mon0 set freq 5180 80 5210; sudo python3 "
                      "/tmp/wifi_sniff.py mon0 3; iw dev mon0 survey dump | "
                      "grep -A3 'in use' | tr -s '\\t ' ' ' | grep -o "
                      "'busy time: [0-9]*'", 60) or []
        five = sniffed(out)
        busy = [int(x.split()[-1]) for x in out
                if x.startswith("busy time") and x.split()[-1].isdigit()]
        check("... on 5 GHz at 80 MHz (channel 36): its two networks' "
              "beacons, the tablet's download (-58 dBm, HE rates); the "
              "channel's survey busy",
              five["bss"].get(ap + "2") == "FlipperOneEmu-5G" and
              five["bss"].get(ap + "3") == "FlipperOneEmu-WPA3" and
              five["to"].get(tablet, 0) >= 50 and
              five["rate"].get("he", 0) >= 50 and
              abs(five["signal"].get(tablet, 0) + 58) <= 2 and
              five["freq"] == [5180] and busy[-1:] and busy[-1] > 0,
              str(out[:24]))
        back = con.run("sudo iw dev mon0 del; nmcli -t -f UUID,TYPE "
                       "connection show | awk -F: '$2 == \"802-11-wireless\" "
                       "{print $1}' | xargs -r sudo nmcli connection delete "
                       f">/dev/null 2>&1; sudo nmcli dev set {w} managed yes; "
                       "for i in $(seq 20); do nmcli -t -f DEVICE,STATE dev | "
                       f"grep -q '^{w}:disconnected$' && break; sleep 1; "
                       f"done; nmcli -t -f DEVICE,STATE dev | grep '^{w}:'",
                       60)
        check("... and back: mon0 gone, the sniffer off (no device left), and "
              "the interface NetworkManager's again, disconnected",
              back == [f"{w}:disconnected"] and
              wait_text(qlog, r"mt7921: the sniffer off", 10, mark), str(back))
        sdr_checks(check, con, qlog)
    # (powered three times running: bluetoothd may still have the controller
    # that left, as it was, when it is first asked)
    cycle = con.run("sudo rfkill block wlan; sleep 3; for i in $(seq 40); do "
                    "lsusb -d 0e8d:7961 >/dev/null || break; sleep 0.5; done; "
                    "lsusb -d 0e8d:7961 | wc -l; ls /sys/class/bluetooth | "
                    "wc -l; sudo rfkill unblock wlan; n=0; "
                    "for i in $(seq 90); do timeout 10 bluetoothctl show "
                    "2>/dev/null | grep -q 'Powered: yes' && n=$((n+1)) || "
                    "n=0; [ $n = 3 ] && break; sleep 1; "
                    "done; timeout 20 bluetoothctl show | grep -c "
                    "'Powered: yes'; sudo dmesg -t | grep -c "
                    "'Loading BT firmware'", 240)
    check("... rfkill blocked: the chip leaves USB; unblocked: back, its "
          "firmware loaded again, powered",
          cycle is not None and cycle[:3] == ["0", "0", "1"] and
          len(cycle) == 4 and cycle[3].isdigit() and int(cycle[3]) > loads,
          str(cycle))
    # the UART between the chips (uart_link.c): UART4, Flipper OS's ttyS1
    # (its console=ttyS4 names no port: OS-05), to the MCU's UART0. With the
    # MCU's uart_echo started, what Linux sends comes back, and linux4.sock
    # (the line, watched) sees it go
    tap = socket.socket(socket.AF_UNIX)
    tap.connect(str(d / "linux4.sock"))
    tap.settimeout(0.2)
    st.cli(d, "uart_echo start", r"control>", 15)
    echo = con.run("sudo sh -c 'stty -F /dev/ttyS1 raw -echo -icanon; "
                   "(timeout 5 cat /dev/ttyS1 > /tmp/uart.txt) & sleep 1; "
                   "printf uart-link-check > /dev/ttyS1; wait'; "
                   "tr -c '[:print:]' . < /tmp/uart.txt; echo", 60) or []
    st.cli(d, "uart_echo stop", r"control>", 15)
    seen = b""
    try:
        while True:
            seen += tap.recv(1 << 16)
    except OSError:
        pass
    tap.close()
    check("the UART between the chips: Linux's ttyS1 (UART4) to the MCU's "
          "UART0, its uart_echo's answer back, the line watched",
          any("uart-link-check" in line for line in echo) and
          b"uart-link-check" in seen, f"{echo} {seen[-60:]!r}")
    eth = con.run("for p in end0 end1; do echo $p "
                  "$(cat /sys/class/net/$p/phydev/phy_id) "
                  "$(cat /sys/class/net/$p/carrier 2>/dev/null || echo -); "
                  "done")
    want = [f"end0 0x001cc916 {1 if net else 0}", "end1 0x001cc916 1"]
    check("the Ethernet ports: an RTL8211F on each, "
          + ("port 1 with a link" if net else "port 1 without (no network)")
          + ", port 2 with one (the LAN host's cable)",
          eth is not None and [e.strip() for e in eth] == want, str(eth))
    if net:
        ping = con.run("ip -4 -br addr show end0; ping -c 2 -W 3 "
                       "$(ip route | awk '/default/{print $3; exit}') "
                       ">/dev/null && echo pinged", 60)
        check("... an address by DHCP, and the gateway answers (passt)",
              bool(ping) and len(ping[0].split()) >= 3 and
              ping[-1].strip() == "pinged", str(ping))
    leased = st.until(lambda: "ping answered by 192.168.77.10" in
                      text_of(d / "lan.log"), 120 * slow, 1)
    lan = con.run("ip -4 -br addr show end1; ping -c 2 -W 3 -I end1 "
                  "192.168.77.1 >/dev/null && echo pinged", 60)
    check("... port 2: an address by DHCP from the LAN's host, which it "
          "answers, and pings",
          leased and bool(lan) and "192.168.77.10/24" in lan[0] and
          lan[-1].strip() == "pinged" and
          "ping from 192.168.77.10" in text_of(d / "lan.log"),
          f"{lan} {text_of(d / 'lan.log')[-200:]!r}")
    freq = con.run("cat /sys/devices/system/cpu/cpufreq/policy0/"
                   "scaling_cur_freq /sys/devices/system/cpu/cpufreq/"
                   "policy4/scaling_cur_freq")
    check("the clusters' clocks over SCMI: cpufreq has both",
          bool(freq) and len(freq) == 2 and
          all(f.strip().isdigit() for f in freq), str(freq))
    idle = con.run("cat /sys/devices/system/cpu/cpuidle/current_driver; "
                   "ls /sys/devices/system/cpu/cpu0/cpuidle 2>/dev/null | "
                   "wc -l", 60) or []
    check("its cores idle with WFI: the tree's power-down idle state "
          "(cpu-sleep), which QEMU's PSCI runs as a WFI, dropped",
          idle == ["none", "0"], str(idle))
    temps = con.run("for z in /sys/class/thermal/thermal_zone*; do "
                    "case $(cat $z/type) in battery-thermal) ;; *-thermal) "
                    "cat $z/temp;; esac; done")     # (not the battery's)
    check("six temperatures from the TSADC (its trims from the OTP)",
          bool(temps) and len(temps) == 6 and
          all(t.strip().isdigit() and 25000 <= int(t) < 85000
              for t in temps), str(temps))
    # the SARADC: the boot strap's divider (UFS, the microSD card, USB:
    # Rockchip's config 8), BOOT1 (the MCU's PWM, its default ID: 0 V) and
    # the board's revision (f0b0c1: 0, f0b1c2: 416); then BOOT1 as the MCU
    # sets it
    adc = ("d=$(dirname $(grep -l 2ae00000.adc /sys/bus/iio/devices/*/name))"
           "; for c in 0 1 2; do cat $d/in_voltage${c}_raw; done")
    codes = [c.strip() for c in con.run(adc) or []]
    rev = st.board_of(d)
    rev_code = "416" if rev == "f0b1c2" else "0"
    check("the SARADC: the boot strap (2862: UFS, SD, USB), BOOT1 (0) and "
          f"the board's revision ({rev_code}: {rev})",
          codes == ["2862", "0", rev_code], str(codes))
    st.cli(d, "saradc set_id 6", r"SARADC ID set to", 10)
    codes = [c.strip() for c in con.run(adc) or []]
    check("... BOOT1 as the MCU sets it (saradc set_id 6: 2048)",
          len(codes) == 3 and codes[1].isdigit() and
          abs(int(codes[1]) - 2048) <= 4, str(codes))
    st.cli(d, "saradc set_id 1", r"SARADC ID set to", 10)

    # a computer on the USB-C port: with the Linux side on, the USB mux has
    # its USB 2 on the RK3576's USB0, where Flipper OS's gadget is
    qout = d / "qemu.out"
    qmark = len(text_of(qout))
    panel.send("usb 2")
    check("a computer plugged in enumerates Flipper OS's USB gadget "
          "(37C1:F12F: NCM, MTP, a serial port)",
          wait_text(qout, r"USB: 37c1:f12f .*configured; its CDC ACM", 120,
                    qmark), text_of(qout)[qmark:][-300:])
    udc = "/sys/class/udc/23000000.usb"
    state = con.run(f"cat {udc}/state {udc}/current_speed")
    check("... configured, at high speed, as Linux sees it",
          state == ["configured", "high-speed"], str(state))
    check("... and its serial port (ttyGS0) carries a line each way",
          *gadget_serial(con, d / "usb.sock"))
    panel.send("usb 0")
    check("unplugged: Linux sees the computer go",
          st.until(lambda: con.run(f"cat {udc}/state") ==
                   ["not attached"], 30))

    # the audio codec on SAI2: Flipper OS's sound card, and a tone through
    # it, as QEMU's wav backend takes what the codec plays (after what was
    # played before, by the HDMI monitor too)
    wav = d / "audio.wav"
    size = wav.stat().st_size if wav.exists() else 44
    card = con.run("cat /proc/asound/NAU8822/id")
    tone = con.run("sox -n -r 48000 -c 2 -b 16 /tmp/tone.wav synth 2 sine "
                   "1000 vol 0.5 && aplay -q -D hw:NAU8822 /tmp/tone.wav && "
                   "echo played", 90)
    check("audio: Flipper OS's sound card (the NAU8822 on SAI2) plays a "
          "tone", card == ["NAU8822"] and bool(tone) and tone[-1] == "played",
          f"{card} {tone}")
    time.sleep(2)                       # (the last of it, to the file)
    got = wav_tone(wav, size)
    check("... and the codec gives it out: 2 s of 1 kHz",
          got is not None and 1.9 <= got[0] <= 2.1 and
          990 <= got[1] <= 1010, str(got))
    hdmi_sound_checks(check, con, panel, d)
    # its internal microphone hears mic.wav (MIC_HZ at MIC_PEAK), which
    # comes out of the ADC as it is at the codec's default gains; the
    # headset's microphone hears nothing. (Since build 2529 the codec's
    # input gain is PipeWire's volume for both, 100 %: +35.25 dB. It is set
    # to the default, 0 dB, for each recording here, and put back after.)
    gain = ("amixer -c NAU8822 cget name='PGA Volume' | "
            "sed -n 's/^  : values=//p'")
    pga = con.run(gain) or []

    blob = base64.b64encode(TONES.encode()).decode()
    con.run(f"echo {blob} | base64 -d > /tmp/tones.py")

    def recorded(command, skip=0):
        """the peak and the tone (Hz) of each channel that @command records
        into /tmp/rec.wav, and all it said; made again if PipeWire had the
        card just then, or set the gain meanwhile (it does when a headset
        goes in or out)"""
        for _ in range(8):
            out = con.run("amixer -q -c NAU8822 cset name='PGA Volume' 16,16; "
                          f"rm -f /tmp/rec.wav; {command}; python3 "
                          f"/tmp/tones.py /tmp/rec.wav {skip} 2>&1 | tail -4; "
                          f"{gain}", 120) or []
            tones = [tuple(float(x) for x in line.split()[1:])
                     for line in out if re.match(r"tone [\d.]+ [\d.]+$", line)]
            if tones and out[-1] == "16,16":
                break
            time.sleep(1)
        return tones, out
    want = MIC_PEAK / 32768
    tones, rec = recorded("arecord -q -D hw:NAU8822 -f S16_LE -r 48000 -c 2 "
                          "-d 2 /tmp/rec.wav")
    check(f"... and its internal microphone records ({MIC_HZ} Hz from "
          "--mic's file, at its level)",
          len(tones) == 2 and abs(tones[0][1] - MIC_HZ) <= 5 and
          abs(tones[0][0] - want) < 0.005 and tones[1][0] < 0.001,
          f"left, right: peak, Hz {tones} (want {want:.4f}, {MIC_HZ}; 0) "
          f"{rec[-6:]}")
    # PipeWire's own (since build 2529, by the card's UCM profile: each
    # microphone a mono source, its side of the ADC)
    mono = "alsa_input.platform-sound.HiFi__Mic__source"
    if con.run("grep -c 'Flipper One NAU8822' /proc/asound/cards") != ["0"]:
        tones, rec = recorded(
            f"(pw-record --target {mono} --channels 1 --rate 48000 --format "
            "s16 /tmp/rec.wav & p=$!; for i in $(seq 100); do [ $(stat -c %s "
            "/tmp/rec.wav || echo 0) -gt 300000 ] && break; sleep 0.2; done; "
            "kill -INT $p; wait $p) >/dev/null 2>&1", 48000)
        check("... and PipeWire's internal microphone, a mono source of its "
              "own, the same",
              len(tones) == 1 and abs(tones[0][1] - MIC_HZ) <= 5 and
              abs(tones[0][0] - want) < 0.005,
              f"peak, Hz {tones} {rec[-6:]}")

    # a headset in the jack (the panel link): its microphone, on the right
    # channel, hears the file too; pulled out, nothing again
    def right_peak():
        tones = recorded("arecord -q -D hw:NAU8822 -f S16_LE -r 48000 -c 2 "
                         "-d 1 /tmp/rec.wav")[0]
        return tones[1][0] if len(tones) == 2 else None
    # (since build 2529 a driver of Linux's own has the jack: a plug, which
    # the MCU reports, has it turn on the codec's microphone bias, by which
    # the MCU then sees the mic and the buttons on the cable)
    driver = con.run("ls -d /sys/bus/platform/drivers/flipper-one-headset "
                     "2>/dev/null")
    if driver:
        blob = base64.b64encode(JACK_WATCH.encode()).decode()
        con.run(f"echo {blob} | base64 -d > /tmp/jack.py; "
                "(sudo python3 /tmp/jack.py > /tmp/jack.out 2>&1 &)", 30)
        st.until(lambda: con.run("cat /tmp/jack.out"), 20 * slow, 1)
    before = len(MCU_HEADSET.findall(st.log_text(d)))

    def jack(what, state):
        """@what in the jack, until the MCU has it as @state"""
        panel.s.sendall(f"headset {what}\n".encode())
        st.until(lambda: MCU_HEADSET.findall(st.log_text(d))[before:][-1:] ==
                 [state], 10 * slow)
        time.sleep(0.5)
    jack("1", "00000011" if driver else "00000001")
    with_headset = right_peak()
    if driver:
        jack("volup", "00001011")
        jack("1", "00000011")
    jack("0", "00000000")
    if driver:
        want = ["0 0", "1 0", "1 1", "1 1 115", "1 1", "0 0"]
        check("a headset in the jack: Linux has the plug from the MCU, then, "
              "its mic's bias turned on, the mic; its volume up button "
              "(KEY_VOLUMEUP) held and let go; and it pulled out",
              st.until(lambda: con.run("cat /tmp/jack.out") == want,
                       10 * slow, 1), str(con.run("cat /tmp/jack.out")))
        con.run("sudo pkill -f /tmp/jack.py")
    without = right_peak()
    check("... and a headset's microphone, plugged in, and not once pulled out",
          with_headset is not None and without is not None and
          abs(with_headset - MIC_PEAK / 32768) < 0.005 and without < 0.001,
          f"{with_headset} {without}")
    if pga and re.fullmatch(r"\d+,\d+", pga[-1]):
        con.run(f"amixer -q -c NAU8822 cset name='PGA Volume' {pga[-1]}")

    # the guest's time against the host's, since its console first answered:
    # the generic timer counts at 24 MHz exactly (QEMU patch 0027; QEMU's own
    # ran 1.6 % fast). The readings' own lengths widen the margin.
    up1 = guest_uptime(con)
    if up0 and up1 and up1[1] > up0[1]:
        span = up1[1] - up0[1]
        ratio = (up1[0] - up0[0]) / span
        slack = (up0[2] + up1[2]) / 2 / span
        check("its clock keeps the host's time (the generic timer at 24 MHz "
              "exactly)", abs(ratio - 1) < 0.004 + slack,
              f"{ratio:.4f} over {span:.0f} s (readings +-{slack:.4f})")
    else:
        check("its clock keeps the host's time (the generic timer at 24 MHz "
              "exactly)", False, f"{up0} {up1}")
    qmark = len(text_of(qlog))
    lmark = len(text_of(linux))
    con.send("systemctl reboot")
    check("reboot: the RK3576 starts again",
          wait_text(qlog, r"the RK3576 starts again", 180 * slow, qmark))
    check("... and the kernel with it",
          wait_text(linux, r"Booting Linux", 60 * slow, lmark))
    lmark = len(text_of(linux))
    check("... to its login again",
          wait_text(linux, r"login:", 600 * slow, lmark) and
          con.ready(60 * slow))

    qmark = len(text_of(qlog))
    mmark = len(text_of(mcu))
    con.send("systemctl poweroff")
    check("power-off: the RK3576 is off (PSCI)",
          wait_text(qlog, r"the RK3576 is off", 180 * slow, qmark))
    if check("... and the MCU cuts its rail",
             wait_text(mcu, r"cutting its power", 60 * slow, mmark) and
             st.until(lambda: panel.rk3576[-1:] == [False], 10)):
        off()                           # (its card as Linux left it)

    qmark = len(text_of(qlog))
    lmark = len(text_of(linux))
    started = False
    for _ in range(6):                  # (the old CPU app may still be on
        st.cli(d, "desktop start_app cpu_app_start", None, 2)  # its way out)
        if wait_text(qlog, r"the RK3576 starts", 10, qmark):
            started = True
            break
    check("the MCU's CPU app switches it on again",
          started and st.until(lambda: panel.rk3576[-1:] == [True], 10))
    check("... and the kernel starts",
          wait_text(linux, r"Booting Linux", 60 * slow, lmark))
    return con


# U-Boot's boot menu on the Flipper's screen: its first entry's rows from row
# 18, 8 rows each, the entry selected drawn light on dark
MENU_ROW0, MENU_ROWS = 18, 8


def uboot_selected(panel):
    """the entry U-Boot's boot menu shows selected (1 ...), or None"""
    px = panel.screen()
    for k in range(1, 14):
        y = MENU_ROW0 + MENU_ROWS * (k - 1)
        if y + MENU_ROWS > st.H - 18:
            break
        if all(sum(px[r * st.LCD_W + x] < 128 for x in range(120, 250)) > 78
               for r in (y + 1, y + MENU_ROWS - 2)):
            return k
    return None


def uboot_listed(linux, want, mark):
    """U-Boot's scan, after @mark in the console's log: the number (Seq) of
    the boot entry whose file is @want's, or None"""
    if not wait_text(linux, r"bootflows, \d+ valid", 600, mark):
        return None
    # (U-Boot's word that its screen's redraw ran past its 50 ms can come in
    # the middle of a line, an entry's among them: out of the way first)
    text = re.sub(r"cyclic function \S+ took too long: \d+us vs \d+us max\n",
                  "", text_of(linux)[mark:].replace("\r", ""))
    listed = re.findall(r"^\s*(\d+)\s+bls\s+ready\s.*/loader/entries/(\S+)$",
                        text, re.M)
    return next((int(n) for n, f in listed if want in f), None)


def reaches_login(d, timeout, after=0, con=None):
    """Linux's login on its console, booted by U-Boot. On a loaded PC the
    disk can take longer to show up than systemd's 90 s (300 on the
    launcher's own command line, not on a boot entry's), and the boot stops
    in its emergency mode: Enter, as it asks, and it goes on"""
    linux, at = d / "linux.log", after
    for _ in range(4):
        if not wait_text(linux, r"login:|Press Enter to continue", timeout,
                         at):
            break
        m = re.search(r"login:|Press Enter to continue", text_of(linux)[at:])
        if m.group() == "login:":
            return True
        print("      (a slow PC: systemd gave up on the disk; Enter, and the "
              "boot goes on)", flush=True)
        at += m.end()
        s = con.s if con else Console(d / "linux.sock").s
        s.sendall(b"\r")
        if not con:
            s.close()
    return False


def uboot_stop(con, linux, mark, timeout=300):
    """U-Boot stopped at its shell: `s` from its start on, until its prompt
    comes after @mark in the console's log (the line cleared then)"""
    end = st.pace() + timeout
    while st.pace() < end:
        if re.search(r"(?m)^=> ?", text_of(linux)[mark:]):
            time.sleep(0.5)
            con.s.sendall(b"\x03")      # (the `s` that came after: away)
            time.sleep(1)
            return True
        try:                            # (never waiting: not read while it
            con.s.send(b"s", socket.MSG_DONTWAIT)   # boots)
        except OSError:
            pass
        time.sleep(0.2)
    return False


def uboot_shell_boot(con, linux, want):
    """from U-Boot's prompt: its scan, and the entry whose file is @want's
    selected and booted, for a U-Boot built without its menu (OS-12). Its
    number, or None"""
    mark = len(text_of(linux))
    con.send("bootflow scan -l")
    seq = uboot_listed(linux, want, mark)
    if seq is not None:
        con.send(f"bootflow select {seq}")
        time.sleep(1)
        con.send("bootflow boot")
    return seq


def uboot_pick(panel, linux, want, mark, shot=None):
    """U-Boot's boot menu, after @mark in the console's log: the entry whose
    file is @want's picked with the pad, and OK. The selection is read off the
    Flipper's screen after each key: U-Boot polls the keys between redraws of
    the screen, which are slow here, so it can miss a short press or repeat a
    long one. Its number and the screen as the menu showed it (saved to
    @shot), or None"""
    seq = uboot_listed(linux, want, mark)
    if seq is None:
        return None
    end, stable = st.pace() + 120, 0
    while True:
        cur = uboot_selected(panel)
        if cur == seq:                  # (and still, 1.5 s on: no repeat of
            stable += 1                 # the last key on its way)
            if stable == 4:
                break
            time.sleep(0.5)
            continue
        stable = 0
        if st.pace() > end:
            return None
        if cur is not None:
            panel.tap("down" if cur < seq else "up", 0.15)
        moved = st.pace() + 6
        while st.pace() < moved and uboot_selected(panel) == cur:
            time.sleep(0.2)
    time.sleep(0.5)
    screen = panel.screen()
    if shot:
        panel.save(shot)
    for _ in range(3):                  # (OK, until U-Boot has it)
        panel.tap("ok", 0.25)
        if wait_text(linux, r"Selected: ", 15, mark):
            break
    return seq, screen


def uboot_rockusb_checks(check, d, port):
    """U-Boot stopped at its shell (`s` at power-on): its rockusb on USB0, in
    Rockusb's Loader mode over USB/IP; then `boot`, on to its menu"""
    sys.path.insert(0, str(ROOT / "scripts"))
    import fo_rockusb
    qout = d / "qemu.out"
    con = Console(d / "linux.sock")
    end, seen = st.pace() + 120, ""
    while st.pace() < end:
        with con.lock:
            seen = ESC.sub("", con.buf)
        if "=>" in seen:
            break
        con.s.sendall(b"s")
        time.sleep(0.3)
    if not check("U-Boot stops at its shell (`s` at power-on)", "=>" in seen):
        con.s.close()
        return
    con.s.sendall(b"\x03")              # (the line: clear)
    time.sleep(1)
    before = text_of(qout).count("flipper-one: USB:")
    con.send("rockusb 0 mmc 0")
    check("its rockusb on USB0: the computer enumerates a Rockusb device "
          "(2207:350e, through U-Boot's own DWC3 driver)",
          st.until(lambda: text_of(qout).count("flipper-one: USB:") > before,
                   60))
    card = d / "sd.img"
    far = card.stat().st_size // 512 - 256      # (clear of the backup GPT)
    try:
        c = fo_rockusb.connect(port=port)
        try:
            ld = fo_rockusb.Loader(c)
            with open(card, "rb") as f:
                first = f.read(8 * 512)
            check("... Rockusb's Loader mode over USB/IP (fo_rockusb.py): "
                  "sectors read are the card's", ld.read_lba(0, 8) == first)
            was = ld.read_lba(far, 128)
            pattern = bytes((i * 7 + 3) & 0xFF for i in range(4096)) * 16
            ld.write_lba(far, pattern)
            back = ld.read_lba(far, 128)
            with open(card, "rb") as f:
                f.seek(far * 512)
                there = f.read(len(pattern))
            check("... and 64 KiB written read back the same, and are in "
                  "the card's image", back == pattern and there == pattern)
            ld.write_lba(far, was)              # (as they were)
        finally:
            c.close()
    except (OSError, ValueError) as e:
        check("Rockusb's Loader mode over USB/IP", False, str(e))
    con.s.sendall(b"\x03")              # (out of rockusb)
    time.sleep(1)
    # (the image's bootcmd, but for its `else run bootcmd`: a U-Boot built
    # without its menu says so and comes back to its prompt, where the
    # bootcmd would scan again for ever: OS-12)
    scan = "bootflow scan -l; if bootflow menu; then cls; bootflow boot; fi"
    with con.lock:
        mark = len(con.buf)
    con.send(scan)

    def taken():                        # (what U-Boot has not read by then
        with con.lock:                  # goes with the connection)
            return scan + "\n" in ESC.sub("", con.buf[mark:]).replace("\r",
                                                                      "")
    st.until(taken, 60, 0.2)
    con.s.close()                       # (the console takes one at a time)


def uboot_checks(check, d, out, port, net):
    linux, qlog = d / "linux.log", d / "qemu.log"
    info = json.loads((ROOT / "firmware" / "os" / str(os_build()) /
                       "os.json").read_text())
    # (its entry's file, with or without its boot counter: once Flipper OS
    # has booted it well, its boot counting takes the "+3-0" off the name,
    # and the reboot's menu lists it so)
    want = f"flipperos-{info['profile']}-{info['version']}"
    panel = st.Panel(d / "panel.sock")
    panel.send("usb 2")                 # (a computer: OS-02)
    uboot_rockusb_checks(check, d, port)
    check("SPL's part: U-Boot and its device tree from the card's u-boot.itb",
          wait_text(qlog, r"SPL: U-Boot at 0x40800000", 20) and
          wait_text(qlog, r"the RK3576 starts", 20), text_of(qlog)[-300:])
    check("U-Boot starts on the board's revision, with the DDR blob's word "
          f"on the DRAM ({MEMORY_GB} GiB)",
          wait_text(linux, r"Model: Flipper One rev\. " +
                    st.board_of(d).upper(), 120) and
          wait_text(linux, rf"DRAM:\s+{MEMORY_GB} GiB", 30))
    before = panel.screen()
    seq = uboot_listed(linux, want, 0)
    menuless = seq is not None and wait_text(linux, r"Menu not supported", 10)
    if menuless:
        # a U-Boot built without its menu (OS-12): the entry booted from its
        # shell, so that the rest of the chain is still checked
        print(f"      (its boot menu: none, build {info['build']}'s U-Boot "
              f"has no menu (OS-12); entry {seq} booted from its shell)")
        con = Console(d / "linux.sock")
        con.send(f"bootflow select {seq}")
        time.sleep(1)
        con.send("bootflow boot")
        time.sleep(1)
        con.s.close()
    else:
        picked = uboot_pick(panel, linux, want, 0, out / "uboot-menu.png")
        check("its boot menu on the Flipper's screen, with the card's boot "
              f"entries; the keys pick {info['profile']} {info['version']}",
              picked is not None and picked[1] != before,
              picked and f"entry {picked[0]}")
    check("... and U-Boot boots it: its kernel, initrd and device tree from "
          "the card's btrfs root",
          wait_text(linux, re.escape(f"/@{info['profile']}/usr/lib/modules/"
                                     f"{info['version']}/vmlinuz"), 120) and
          wait_text(linux, r"Starting kernel", 300))
    check("... the kernel with a seed for KASLR (U-Boot's, from the TRNG)",
          wait_text(linux, r"KASLR enabled", 60))
    check("... and all of the DRAM past TF-A's 2 MiB",
          wait_text(linux, dram_range(), 30))
    if not check("Flipper OS reaches its login", reaches_login(d, 1200)):
        return None
    con = Console(d / "linux.sock")
    check("its console answers", con.ready(300))
    cmdline = con.run("cat /proc/cmdline", 60) or [""]
    check("its command line: the boot entry's options, as U-Boot gave them",
          cmdline[0].strip() == info["options"], cmdline[0][:120])
    # the 5G modem in the M.2 slot (run --modem): a Quectel RM520N-GL on USB
    # 3, the hub's SuperSpeed port 4 (2-1.4), on once Linux's tree has the
    # slot's supply up and its power-off and reset lines released; its five
    # interfaces as the module's (DIAG, NMEA, AT, AT: option's ttyUSB0-3;
    # QMI: qmi_wwan's), ModemManager's ports as on the device; it registers
    # it (LTE with an NR cell), NetworkManager lists it; and, from build 2513,
    # connects its data by itself (its gsm profile autoconnects, with no
    # APN), where the modem has a network (passt)
    auto = net and modem_data_by_itself(con)
    up = "connected" if auto else "registered"
    modem = con.run(
        "lsusb -d 2c7c:0801 | grep -c RM520N; basename $(readlink "
        "/sys/class/usbmisc/cdc-wdm0/device); cat "
        "/sys/bus/usb/devices/2-1.4/speed; for i in 0 1 2 3 4; do basename "
        "$(readlink /sys/bus/usb/devices/2-1.4:1.$i/driver); done | xargs; "
        "for i in $(seq 60); do "
        f"mmcli -m 0 2>/dev/null | grep -q 'state: .*{up}' && break; "
        "sleep 1; done; mmcli -L >/dev/null 2>&1 || { systemctl show "
        "ModemManager -p ActiveState -p SubState -p Result -p NRestarts | "
        "xargs; sudo journalctl -b -u ModemManager --no-pager | tail -8; }; "
        "mmcli -m 0 -J | python3 -c \"import json, sys; "
        "m = json.load(sys.stdin)['modem']; g = m['generic']; "
        "print(g['state'], m['3gpp']['registration-state'], "
        "m['3gpp']['operator-name'], ','.join(g['access-technologies']), "
        "g['signal-quality']['value']); print(' '.join(g['ports']))\"; "
        "nmcli -t -f DEVICE,TYPE device | grep -c '^cdc-wdm0:gsm$'",
        150) or []
    check("the 5G modem in the M.2 slot (run --modem): a Quectel RM520N-GL "
          "on USB 3 (2-1.4), its interfaces as the module's (ttyUSB0-3, "
          "QMI), ModemManager's ports as on the device, registered "
          "(FlipperOneEmu, LTE with 5G NR, 78 %), NetworkManager's" +
          (", which connects its data by itself (Flipper OS's own "
           "connection, no APN)" if auto else ""),
          modem == ["1", "2-1.4:1.4", "5000",
                    "option option option option qmi_wwan",
                    f"{up} home FlipperOneEmu lte,5gnr 78",
                    "cdc-wdm0 (qmi) ttyUSB0 (ignored) ttyUSB1 (gps) ttyUSB2 "
                    "(at) ttyUSB3 (at) wwu1u4i4 (net)", "1"], str(modem))
    # ... its GNSS receiver, as the module's is used (ModemManager's
    # gps-unmanaged: AT's +QGPS=1; the NMEA read off ttyUSB1, raw): no fix
    # for its first 8 s, then $GPGGA and $GPRMC with one, where the launcher
    # puts it (Greenwich unless told); stopped again
    gnss = con.run(
        "sudo mmcli -m any --location-enable-gps-unmanaged >/dev/null 2>&1; "
        "echo $?; sudo stty -F /dev/ttyUSB1 raw -echo; sudo timeout 12 cat "
        "/dev/ttyUSB1 | tr -d '\\r' | grep -E '^\\$GP(GGA|RMC),[0-9]' | "
        "tail -2; sudo mmcli -m any --location-disable-gps-unmanaged "
        ">/dev/null 2>&1; echo $?", 90) or []
    fix = sorted(gnss[1:-1])
    check("... its GNSS receiver, started as on the device (ModemManager's "
          "gps-unmanaged), its NMEA on ttyUSB1: a fix (Greenwich: "
          "51 28.6764 N, 0 00.0876 W), then stopped",
          gnss[:1] == ["0"] and gnss[-1:] == ["0"] and len(fix) == 2 and
          ",5128.676400,N,00000.087600,W,1,08," in fix[0] and
          fix[1].startswith("$GPRMC,") and ",A,5128.676400,N," in fix[1],
          str(gnss))
    diag_checks(check, con, d, qlog)
    if auto:
        # ... its data (the launcher's -nic passt,model=rm520n) on Flipper
        # OS's own connection, up since boot: a call (WDS's Start Network,
        # no APN), raw IP through passt, which gave the modem its address;
        # the gateway answers through it; hung up, the modem registered, and
        # so it stays (NetworkManager does not dial again a connection that
        # was taken down); up again, connected
        data = con.run(
            "C=$(nmcli -g GENERAL.CONNECTION device show cdc-wdm0); echo $C; "
            "W=$(nmcli -g GENERAL.IP-IFACE device show cdc-wdm0); echo $W; "
            "G=$(nmcli -g IP4.GATEWAY device show cdc-wdm0); "
            "ip -4 -o addr show dev $W | wc -l; ping -c 3 -W 3 -I $W $G | "
            "grep -c ' 0% packet loss'; S='import json, sys; print(json.load("
            "sys.stdin)[\"modem\"][\"generic\"][\"state\"])'; "
            "mmcli -m 0 -J | python3 -c \"$S\"; sudo nmcli connection down "
            "\"$C\" >/dev/null 2>&1; sleep 10; mmcli -m 0 -J | python3 -c "
            "\"$S\"; sudo timeout 90 nmcli connection up \"$C\" >/dev/null "
            "2>&1; echo $?; mmcli -m 0 -J | python3 -c \"$S\"", 200) or []
        check("... its data (a call, raw IP through passt) on Flipper OS's "
              "own connection (cellular), up since boot: an address on its "
              "interface, the gateway answering through it; hung up, "
              "registered, and not dialled again; up again, connected",
              data == ["cellular", "wwu1u4i4", "1", "1", "connected",
                       "registered", "0", "connected"], str(data))
    elif net:
        # ... its data (the launcher's -nic passt,model=rm520n): a call
        # (WDS's Start Network) on a gsm connection of NetworkManager's, raw
        # IP through passt, which gave the modem its address; the gateway
        # answers through it; hung up, the modem is registered again. (Its
        # own name: a kept card may remember the 5 GHz Wi-Fi network,
        # FlipperOneEmu-5G, which `up` by that name would start instead.
        # Not autoconnected: only the `up` starts it)
        data = con.run(
            "sudo nmcli connection add type gsm ifname '*' con-name "
            "FlipperOneEmu-Modem apn internet autoconnect no >/dev/null 2>&1; "
            "sudo timeout 90 "
            "nmcli connection up FlipperOneEmu-Modem >/dev/null 2>&1; echo $?; "
            "W=$(nmcli -g GENERAL.IP-IFACE device show cdc-wdm0); echo $W; "
            "G=$(nmcli -g IP4.GATEWAY device show cdc-wdm0); "
            "ip -4 -o addr show dev $W | wc -l; ping -c 3 -W 3 -I $W $G | "
            "grep -c ' 0% packet loss'; S='import json, sys; print(json.load("
            "sys.stdin)[\"modem\"][\"generic\"][\"state\"])'; "
            "mmcli -m 0 -J | python3 -c \"$S\"; sudo nmcli connection down "
            "FlipperOneEmu-Modem >/dev/null 2>&1; sudo nmcli connection "
            "delete FlipperOneEmu-Modem >/dev/null 2>&1; sleep 2; mmcli -m 0 "
            "-J | "
            "python3 -c \"$S\"", 200) or []
        check("... its data (a call, raw IP through passt): NetworkManager "
              "connects it, an address on its interface, the gateway "
              "answering through it; hung up, registered again",
              data == ["0", "wwu1u4i4", "1", "1", "connected",
                       "registered"],
              str(data))
    # ... W_DISABLE1#, its airplane mode (Linux's rfkill "M.2 WWAN", the
    # RK3576's GPIO2_B4): blocked, the module in airplane mode by the pin
    # (DMS's low power, hardware restricted) and ModemManager's modem off
    # the network; unblocked, online and registered again (and, where
    # Flipper OS connects the data by itself, connected again)
    mode = ("sudo qmicli -d /dev/cdc-wdm0 -p --dms-get-operating-mode | "
            "grep -o \"'[a-z-]*'\" | tr -d \"'\" | xargs; mmcli -m 0 -K | "
            "awk -F': ' '/modem.generic.state /{print $2}'")
    plane = con.run(
        "R=$(rfkill list | awk -F: '/: M.2 WWAN:/{print $1; exit}'); "
        "sudo rfkill block $R; for i in $(seq 30); do mmcli -m 0 -K | "
        "grep -q 'modem.3gpp.registration-state *: home' || break; sleep 1; "
        f"done; sleep 2; {mode}; sudo rfkill unblock $R; for i in "
        "$(seq 60); do mmcli -m 0 2>/dev/null | grep -q 'state: "
        f".*{up}' && break; sleep 1; done; {mode}", 200) or []
    check("... W_DISABLE1# (Linux's rfkill \"M.2 WWAN\"): blocked, airplane "
          "mode by the pin (DMS: low power, hardware restricted), off the "
          "network; unblocked, online and registered again" +
          (", its data connected again by itself" if auto else ""),
          len(plane) == 4 and plane[0] == "low-power yes" and
          plane[1] not in ("registered", "connected") and
          plane[2] == "online no" and plane[3] == up, str(plane))
    sms_checks(check, con, d, qlog)
    sms_at_checks(check, con, d, qlog, up)
    qmark, lmark = len(text_of(qlog)), len(text_of(linux))
    con.send("systemctl reboot")
    if menuless:                        # (its autoboot would loop: OS-12)
        stop = threading.Thread(target=uboot_stop, args=(con, linux, lmark),
                                daemon=True)
        stop.start()
    check("reboot: the RK3576 starts again, at U-Boot",
          wait_text(qlog, r"the RK3576 starts again", 300, qmark) and
          wait_text(linux, r"U-Boot 20\d\d", 120, lmark))
    if menuless:
        stop.join(300)
        check("... stopped at its shell (no menu: OS-12), and from there "
              "the kernel",
              re.search(r"(?m)^=> ?", text_of(linux)[lmark:]) is not None and
              uboot_shell_boot(con, linux, want) is not None and
              wait_text(linux, r"Booting Linux", 300, lmark))
    else:
        check("... its menu again, and from there the kernel",
              uboot_pick(panel, linux, want, lmark) is not None and
              wait_text(linux, r"Booting Linux", 300, lmark))
    lmark = len(text_of(linux))
    if not check("... to its login again",
                 reaches_login(d, 1200, lmark, con) and con.ready(300)):
        return con
    # the device tree's reboot mode: BOOT_BROM_DOWNLOAD in PMU0_GRF, which
    # the boot ROM takes at the reset
    qmark = len(text_of(qlog))
    seen = text_of(d / "qemu.out").count("flipper-one: USB: 2207:350e")
    con.send("sudo systemctl reboot --reboot-argument=maskrom")
    check("a reboot into the MaskROM (systemctl's --reboot-argument=maskrom): "
          "the RK3576 starts again there, from the boot mode Linux wrote",
          wait_text(qlog, r"waits in its MaskROM", 300, qmark))
    check("... which the computer enumerates (2207:350e)",
          st.until(lambda: text_of(d / "qemu.out").count(
              "flipper-one: USB: 2207:350e") > seen, 30))
    return con


def image_version(uf2):
    """the picobin version item of a .uf2's image, which the boot ROM compares
    between slots: (MAJOR << 8 | MINOR, PATCH << 8 | STAGE), the stage N for
    X.Y.Z-rcN, 0xFF for a release, both 0 for an untagged build (the MCU
    firmware's #343; before it, the patch alone); None without one"""
    data, parts = pathlib.Path(uf2).read_bytes(), {}
    for off in range(0, len(data) - 511, 512):
        m0, m1, flags, addr, size = struct.unpack_from("<5I", data, off)
        if (m0, m1) == (0x0A324655, 0x9E5D5157) and not flags & 0x8001:
            parts[addr] = data[off + 32:off + 32 + size]   # (not picotool's
    if not parts:                                         # RP2350-E10 block)
        return None
    base = min(parts)
    image = bytearray(max(a + len(p) for a, p in parts.items()) - base)
    for a, p in parts.items():
        image[a - base:a - base + len(p)] = p
    for at in range(0, len(image) - 3, 4):
        if struct.unpack_from("<I", image, at)[0] != 0xFFFFDED3:
            continue                    # (a block: its items up to LAST)
        i, kinds, version = at + 4, set(), None
        while i + 8 <= len(image):
            h = struct.unpack_from("<I", image, i)[0]
            kind = h & 0xFF
            words = (h >> 8) & (0xFFFF if kind & 0x80 else 0xFF)
            if h == 0xAB123579 or kind == 0xFF or not words:
                break
            kinds.add(kind)
            if kind == 0x48 and words >= 2:             # VERSION
                minor, major = struct.unpack_from("<HH", image, i + 4)
                version = major, minor
            i += 4 * words
        if 0x42 in kinds and version:   # an image's (IMAGE_TYPE), not the
            return version              # partition table's own version
    return None


def version_texts(version):
    """how Flipper OS prints an image's version: its kernel's (up to 2517 at
    least: the patch register whole) and as its MCU-version branch fixes it
    (X.Y.Z, and -rcN for a release candidate); an untagged build 0.0.0"""
    if version is None:
        return set()
    major, patch = version
    head, stage = f"{major >> 8}.{major & 0xFF}", patch & 0xFF
    rc = f"-rc{stage}" if stage not in (0, 0xFF) else ""
    return {f"{head}.{patch}", f"{head}.{patch >> 8}{rc}"}


def mcu_update_checks(check, d, out, port, fw):
    linux, mcu = d / "linux.log", d / "mcu.log"
    sysfs = "/sys/bus/platform/drivers/flipper-one-fw-update/*"
    want = version_texts(image_version(fw))    # (the running image's too:
    #                                             its recovery build's)
    if not check("Flipper OS reaches its login",
                 wait_text(linux, r"login:", 1200)):
        return None
    con = Console(d / "linux.sock")
    check("its console answers", con.ready(300))

    def state():
        got = con.run("for f in firmware_version staged_version boot_slot "
                      f"boot_type; do echo $(cat {sysfs}/$f); done", 60) or []
        return [line.strip() for line in got]
    now = state()
    check("the MCU's updater, over I2C: its firmware's version (its image's "
          "version item: an untagged build's 0.0.0), slot A, a normal boot",
          len(now) == 4 and now[0] in want and now[2:] == ["A", "normal"],
          f"{now} {sorted(want)}")
    size = fw.stat().st_size
    got = con.run("G=$(ip route | awk '/default/{print $3; exit}'); "
                  f"curl -s -o /tmp/fw.uf2 http://$G:{port}/{fw.name} && "
                  "stat -c %s /tmp/fw.uf2", 300)
    t0 = time.time()
    sent = bool(got) and got[-1].strip() == str(size) and con.run(
        "D=/sys/class/firmware/flipper-one-mcu; "
        "echo 1 | sudo tee $D/loading >/dev/null; "
        "sudo dd if=/tmp/fw.uf2 of=$D/data bs=64k status=none; "
        "echo 0 | sudo tee $D/loading >/dev/null; echo sent", 300) == ["sent"]
    idle = False
    while sent and time.time() - t0 < 1800:
        status = con.run("cat /sys/class/firmware/flipper-one-mcu/status", 60)
        if status and status[0].strip() == "idle":
            idle = True
            break
        time.sleep(10)
    now = state()
    check(f"its own image ({size} bytes) over port 1's network, to the MCU "
          f"through the firmware class, staged in slot B "
          f"({time.time() - t0:.0f} s over I2C), its version the image's",
          idle and len(now) == 4 and now[1] in want and
          wait_text(mcu, r"\[Updater\] Image staged at", 10), f"{got} {now}")
    mmark, lmark = len(text_of(mcu)), len(text_of(linux))
    con.send("sudo systemctl reboot")
    check("reboot: the MCU boots the staged image (the boot ROM's flash-update "
          "boot) and buys it",
          wait_text(mcu, r"Booting the staged image", 600, mmark) and
          wait_text(mcu, r"Flash-update boot: committing new image", 120,
                    mmark) and
          wait_text(mcu, r"Current FW slot: B", 60, mmark))
    back = wait_text(linux, r"login:", 1500, lmark) and con.ready(300)
    now = state() if back else []
    check("... and powers Flipper OS again, which reads slot B and a "
          "flash-update boot, the image's version",
          back and len(now) == 4 and now[0] in want and
          now[2:] == ["B", "flash-update"],
          str(now))
    return con


def maskrom_checks(check, d, out, port, loader):
    sys.path.insert(0, str(ROOT / "scripts"))
    import fo_rockusb
    qlog, qout = d / "qemu.log", d / "qemu.out"
    rock = [sys.executable, str(ROOT / "scripts" / "fo_rockusb.py"),
            "--port", str(port)]

    def enumerated():
        return text_of(qout).count("flipper-one: USB: 2207:350e")

    panel = st.Panel(d / "panel.sock")
    check("a blank device: its boot ROM finds nothing to boot on the UFS's "
          "boot LU or the card, and waits in its MaskROM",
          wait_text(qlog, r"finds nothing to boot", 60) and
          wait_text(qlog, r"waits in its MaskROM", 10))
    panel.send("usb 2")
    check("a computer enumerates its USB download (2207:350e)",
          st.until(lambda: enumerated() > 0, 15))
    listed = subprocess.run(rock + ["list"], capture_output=True, text=True,
                            timeout=30).stdout
    check("fo_rockusb.py list: a Rockusb device",
          "2207:350e" in listed and "(Rockusb)" in listed, listed.strip())
    c, mark = None, len(text_of(qlog))
    try:
        c = fo_rockusb.connect(port=port)
        c.control(0x40, 0x0C, 0, 0x471, data=bytes(100) + b"\x12\x34")
        check("0x471 code with a wrong CRC: dropped",
              wait_text(qlog, r"failed its CRC", 5, mark))
        fo_rockusb.write_area(c, 0x471, bytes(range(256)) * 20)
        check("0x471 code with its CRC, in two requests: it runs (the "
              "machine's DDR blob)", wait_text(qlog, r"0x471 code ran", 5,
                                               mark))
        if not loader:
            seen = enumerated()
            (d / "ddr.bin").write_bytes(bytes(range(256)) * 20)
            (d / "usbplug.bin").write_bytes(b"usbplug" + bytes(1000))
            fo_rockusb.write_area(c, 0x472, b"usbplug" + bytes(1000))
            check("0x472 code with no FIT in it, a usbplug: the device "
                  "leaves the bus and comes back (the machine's Loader mode)",
                  wait_text(qlog, r"a usbplug, which the machine plays", 5,
                            mark) and st.until(lambda: enumerated() > seen, 15))
    except (OSError, ValueError) as e:
        check("the maskrom protocol over USB/IP", False, str(e))
    finally:
        if c:
            c.close()
    if not loader:
        loader_checks(check, d, port, rock, enumerated)
    if loader:
        before = panel.screen()
        t = time.time()
        r = subprocess.run(rock + ["download-boot", str(loader)],
                           capture_output=True, text=True, timeout=600)
        check(f"download-boot {loader.name} ({time.time() - t:.0f} s): SPL in "
              "Falcon mode starts its kernel",
              r.returncode == 0 and
              wait_text(qlog, r"SPL \(Falcon\): the kernel at", 30, mark) and
              wait_text(qlog, r"starts what the boot ROM's USB download", 10,
                        mark), (r.stdout + r.stderr).strip()[-300:])
        check("... and the installer's interface comes up (its console's "
              "Selections), on the Flipper's screen too",
              wait_text(d / "linux.log", r"Selections", 180) and
              st.until(lambda: panel.screen() != before, 30))
        time.sleep(5)
        panel.save(out / "installer.png")
    # the MCU's Maskrom: MASKROM_EN when it switches the rail on (its CPU
    # app's Power menu, for Stop, takes keys once the app has settled)
    st.wait_log(d, r"CPU app started", 30)
    time.sleep(5)
    mark, seen = len(text_of(qlog)), enumerated()
    apps = st.log_text(d).count("Application stopped")
    panel.tap("power")
    time.sleep(1.5)
    panel.tap("ok")
    check("Stop: the RK3576 off, the MCU's desktop",
          wait_text(qlog, r"the RK3576 is off", 30, mark) and
          st.until(lambda: st.log_text(d).count("Application stopped") >
                   apps, 15))
    st.cli(d, "desktop start_app cpu_app_maskrom", None, 1)
    check("the MCU's Maskrom (MASKROM_EN): the RK3576 in its USB download "
          "again", wait_text(qlog, r"waits in its MaskROM", 15, mark))
    check("... which the computer enumerates again",
          st.until(lambda: enumerated() > seen, 15))


def loader_checks(check, d, port, rock, enumerated):
    """Rockusb's Loader mode, as the machine plays a usbplug: its commands,
    the UFS's LU 0 and the card behind it (their images read where it
    wrote), its reset"""
    import fo_rockusb
    qlog = d / "qemu.log"

    def image_at(name, lba, n):         # (the image's bytes there alone)
        with open(d / name, "rb") as f:
            f.seek(lba * fo_rockusb.SECTOR)
            return f.read(n)

    def run(*args):
        r = subprocess.run(rock + list(args), capture_output=True, text=True,
                           timeout=60)
        return (r.stdout + r.stderr).strip()

    c = None
    try:
        c = fo_rockusb.connect(port=port)
        desc = c.control(0x80, 6, 0x0100, 0, 18)
        check("its device descriptor says Loader (bcdUSB 2.01, as rockusb "
              "and rkdeveloptool tell it)", desc[2:4] == b"\x01\x02",
              desc[:4].hex(" "))
        ld = fo_rockusb.Loader(c)
        chip = ld.command(0x1B, 16)
        check("chip-info: the RK3576's (6753)", chip[:4] == b"6753",
              chip.hex(" "))
        # (LU 0 as the launcher gives it: the UFS (64 GB, or 128) less
        # 160 MiB for the other LUs, in whole 4 MiB allocation units)
        lu0 = (ufs_aus() - 40) * (4 << 20)
        for name, image, index, size in (
                ("the UFS's LU 0", "ufs.img", 12, lu0),
                ("the card", "sd.img", 2, (d / "sd.img").stat().st_size)):
            if index != 12:
                ld.command(0x2A, 0, False, opcode=index)
            bits = int.from_bytes(ld.command(0x2B, 4), "little")
            sectors = size // fo_rockusb.SECTOR
            info = ld.command(0x1A, 11)
            check(f"{name}: storage {index}, flash-info its {sectors} "
                  "sectors", bits == 1 << index and
                  int.from_bytes(info[:4], "little") == sectors,
                  f"storage bits {bits:#x}, {info.hex(' ')}")
            lba, data = sectors - 1000, os.urandom(64 << 10)
            ld.write_lba(lba, data)
            back = ld.read_lba(lba, len(data) // fo_rockusb.SECTOR)
            check(f"... 64 KiB written at sector {lba} read back the same, "
                  f"and are in {image}", back == data and
                  image_at(image, lba, len(data)) == data)
            ld.command(0x25, 0, False, lba, len(data) // fo_rockusb.SECTOR,
                       cdb=0x0A)
            zero = bytes(len(data))
            check("... erased: zeros, there and in the image",
                  ld.read_lba(lba, len(data) // fo_rockusb.SECTOR) == zero
                  and image_at(image, lba, len(data)) == zero)
            try:
                ld.read_lba(sectors, 1)
                past = "read"
            except IOError as e:
                past = str(e)
            check("... a read past its end fails", "failed (status 1)" in past,
                  past)
        ld.command(0x2A, 0, False, opcode=12)
        lba, data = lu0 // fo_rockusb.SECTOR - 10000, os.urandom(4 << 20)
        t0 = time.monotonic()
        ld.write_lba(lba, data)
        t1 = time.monotonic()
        back = ld.read_lba(lba, len(data) // fo_rockusb.SECTOR)
        t2 = time.monotonic()
        ld.command(0x25, 0, False, lba, len(data) // fo_rockusb.SECTOR,
                   cdb=0x0A)
        print(f"      (Rockusb: 4 MiB written in {t1 - t0:.1f} s, read back "
              f"in {t2 - t1:.1f} s{'' if back == data else ', NOT the same'})")
    except (OSError, ValueError) as e:
        check("Rockusb's Loader mode over USB/IP", False, str(e))
    finally:
        if c:
            c.close()
    out = "\n".join(run(c) for c in ("capability", "storage", "flash-id"))
    check("fo_rockusb.py capability, storage and flash-id: direct LBA, a "
          "switch of storage; the UFS; SATA (a SCSI disk to the usbplug)",
          "switch storage" in out and "12 (ufs)" in out and "'SATA '" in out,
          out)

    # write-bmap: an image's mapped ranges alone (a 4 MiB one with two),
    # onto the card filled with a marker first: the rest keeps the marker
    block, ranges = 4096, ((0, 1), (512, 519))
    img = bytearray(4 << 20)
    for first, last in ranges:
        img[first * block:(last + 1) * block] = os.urandom(
            (last - first + 1) * block)
    (d / "bmap.img").write_bytes(img)
    sums = [hashlib.sha256(img[f * block:(l + 1) * block]).hexdigest()
            for f, l in ranges]
    (d / "bmap.img.bmap").write_text(
        "<?xml version=\"1.0\" ?>\n<bmap version=\"2.0\">\n"
        f"<ImageSize> {len(img)} </ImageSize>\n"
        f"<BlockSize> {block} </BlockSize>\n"
        f"<BlocksCount> {len(img) // block} </BlocksCount>\n"
        "<ChecksumType> sha256 </ChecksumType>\n<BlockMap>\n" +
        "".join(f'<Range chksum="{s}"> {f}-{l} </Range>\n'
                for (f, l), s in zip(ranges, sums)) +
        "</BlockMap>\n</bmap>\n")
    c = None
    try:
        c = fo_rockusb.connect(port=port)
        ld = fo_rockusb.Loader(c)
        ld.command(0x2A, 0, False, opcode=2)
        ld.write_lba(0, b"\xa5" * len(img))
    except (OSError, ValueError) as e:
        check("the card filled with a marker", False, str(e))
    finally:
        if c:
            c.close()
    out = run("write-bmap", str(d / "bmap.img"))
    on_card = image_at("sd.img", 0, len(img))
    mapped = {b for f, l in ranges for b in range(f, l + 1)}
    check("fo_rockusb.py write-bmap: the image's two mapped ranges onto the "
          "card (their SHA-256 checked), its other blocks left as they were",
          "in 2 ranges" in out and all(
              on_card[b * block:(b + 1) * block] ==
              (img[b * block:(b + 1) * block] if b in mapped
               else b"\xa5" * block) for b in range(len(img) // block)),
          out[-120:])

    def maskrom_again(what, seen):
        c = None
        try:
            check(f"{what}: which the computer enumerates again",
                  st.until(lambda: enumerated() > seen, 15))
            c = fo_rockusb.connect(port=port)
            desc = c.control(0x80, 6, 0x0100, 0, 18)
            check("... a MaskROM again (bcdUSB 2.00)",
                  desc[2:4] == b"\x00\x02", desc[:4].hex(" "))
        except (OSError, ValueError) as e:
            check(f"{what}: the MaskROM", False, str(e))
        finally:
            if c:
                c.close()

    kept = TEMPLATE / "sd.img"
    if not kept.exists():
        mark, seen = len(text_of(qlog)), enumerated()
        out = run("reset")
        check("reset: the RK3576 starts again, finds nothing to boot, and "
              "waits in its MaskROM", out == "reset" and
              wait_text(qlog, r"finds nothing to boot", 15, mark) and
              wait_text(qlog, r"waits in its MaskROM", 10, mark), out)
        maskrom_again("the reset", seen)
        return
    with open(kept, "rb") as f:         # (U-Boot's part of it alone)
        boot = f.read(12 << 20)
    c = None
    try:
        c = fo_rockusb.connect(port=port)
        ld = fo_rockusb.Loader(c)
        ld.command(0x2A, 0, False, opcode=2)
        t0 = time.monotonic()
        ld.write_lba(0, boot)
        took = time.monotonic() - t0
        check(f"Flipper OS's U-Boot (the kept card's first 12 MiB) written to "
              f"the card ({took:.1f} s), as rkdeveloptool's wl would",
              image_at("sd.img", 0, len(boot)) == boot)
    except (OSError, ValueError) as e:
        check("U-Boot written to the card", False, str(e))
    finally:
        if c:
            c.close()
    mark, seen = len(text_of(qlog)), enumerated()
    out = run("reset", "maskrom")
    check("reset maskrom (rkdeveloptool's rd 3): the RK3576 starts again in "
          "its MaskROM, the card's U-Boot notwithstanding",
          out == "reset (maskrom)" and
          wait_text(qlog, r"waits in its MaskROM", 15, mark) and
          "SPL" not in text_of(qlog)[mark:], out)
    maskrom_again("reset maskrom", seen)
    seen = enumerated()
    out = run("download-sram", str(d / "ddr.bin")) + "\n" + \
        run("download-ddr", str(d / "usbplug.bin"))
    check("the usbplug again (download-sram, download-ddr): the Loader mode",
          wait_text(qlog, r"a usbplug, which the machine plays", 15, mark) and
          st.until(lambda: enumerated() > seen, 15), out)
    mark = len(text_of(qlog))
    out = run("reset")
    check("reset: the boot ROM boots the card, U-Boot as the PC wrote it",
          out == "reset" and
          wait_text(qlog, r"SPL: U-Boot at 0x40800000", 15, mark) and
          wait_text(qlog, r"the RK3576 starts", 10, mark), out)


def module_checks(check, d):
    """a module of one's own on the GPIO header (run --module, with
    examples/module-hub.json): a hub, an RP2350 with MicroPython on it, a
    u-blox receiver, and a HackRF Pro and a Proxmark 5 whose supplies the
    RP2350 switches; Flipper OS talks to them with scripts/module_usb.py,
    sent in through passt's gateway"""
    linux, qlog = d / "linux.log", d / "qemu.log"
    if not check("Flipper OS reaches its login",
                 wait_text(linux, r"login:", 1200)):
        return None
    con = Console(d / "linux.sock")
    if not check("its console answers", con.ready(300)):
        return con
    server = serve({"module_usb.py": ROOT / "scripts" / "module_usb.py"})
    usb = "sudo python3 /tmp/module_usb.py"
    got = con.run(
        "G=$(ip route | awk '/default/{print $3; exit}'); curl -sS -o "
        f"/tmp/module_usb.py http://$G:{server.server_address[1]}/"
        "module_usb.py && for i in $(seq 60); do ls /dev/serial/by-id 2>"
        "/dev/null | grep -q MicroPython && break; sleep 1; done; "
        f"{usb} list | grep '^1-1.1'", 200) or []
    server.shutdown()
    hub = ["1-1.1 0424:2514 480",
           "1-1.1.1 2e8a:0005 12 Board in FS mode",
           "1-1.1.2 1546:01a9 12 u-blox GNSS receiver"]
    check("a module's hub on the GPIO header's USB (a USB2514B at 1-1.1, "
          "high speed), its RP2350 with MicroPython and its u-blox receiver "
          "behind it (full speed); the HackRF and the Proxmark, whose "
          "supplies are off, not there", [x.strip() for x in got] == hub,
          str(got))

    def python(*lines):
        quoted = " ".join("'" + x + "'" for x in lines)
        return [x.removeprefix("python ") for x in
                con.run(f"{usb} python {quoted}", 120) or []]
    ina = ("i = I2C(0, scl=Pin(1), sda=Pin(0)); print([(int.from_bytes("
           "i.readfrom_mem(65, r, 2), \"big\") >> 3) * 40 // s for r, s in "
           "((1, 20), (3, 50), (5, 50))])")
    got = python("from machine import Pin, ADC, I2C",
                 "print(Pin(5, Pin.IN).value(), ADC(0).read_u16() * 3300 // "
                 "65535, ADC(4).read_u16() * 3300 // 65535)", ina)
    check("... MicroPython's prompt on its port: the board's strap on GP5, "
          "2.5 V on its first ADC input, an RP2350A's temperature sensor on "
          "the fifth; the INA3221 on its I2C0: 122 mA in all, none to the "
          "radios", got[:1] == ["1 2500 705"] and got[1:] == ["[122, 0, 0]"],
          str(got))
    on = "a = Pin(2, Pin.OUT, value=1); b = Pin(3, Pin.OUT, value=1)"
    seen = "for i in $(seq 40); do [ $(" + usb + " list | grep -c " \
        "'^1-1.1.[34] ') = {} ] && break; sleep 0.5; done; " + usb + \
        " list | grep '^1-1.1.[34] '"
    python(on)
    got = con.run(seen.format(2), 120) or []
    now = python(ina)
    check("... its GP2 and GP3 up: the HackRF Pro there (1d50:6089, high "
          "speed) and the Proxmark (9ac4:4b8f), 260 and 150 mA of 532",
          got == ["1-1.1.3 1d50:6089 480 HackRF Pro",
                  "1-1.1.4 9ac4:4b8f 12 proxmark3"] and
          now == ["[532, 260, 150]"], str(got + now))
    got = con.run(f"{usb} hackrf --rate 2 --freq 100 --seconds 1.5 --at 100 "
                  "--at -400", 120) or []
    levels = [float(x.split()[3]) for x in got
              if x.startswith("hackrf level")]
    check("... the HackRF receives at 2 MSps, 100 MHz: the scene's broadcast "
          "station 100 kHz up, nothing 400 kHz down",
          got[:1] == ["hackrf 2026.01.3 5"] and len(levels) == 2 and
          -45 < levels[0] < -5 and levels[1] < levels[0] - 25, str(got))
    got = con.run(f"{usb} proxmark --seconds 1; {usb} gnss --seconds 2.5",
                  120) or []
    text = "\n".join(got)
    speed = re.search(r"^proxmark speed (\d+)$", text, re.M)
    check("... the Proxmark answers its client's frames (a ping; its own "
          "speed test: more than 50 kB/s; the NTAG on its antenna), the "
          "GNSS receiver has its fix where --gnss put it, from 32 "
          "satellites (NMEA; UBX-NAV-SAT)",
          speed is not None and int(speed.group(1)) > 50000 and
          "proxmark tag 04689571fa5c64" in got and
          re.search(r"^gnss \d+ \d+ 1 5231\.20000N 01324\.30000E$", text,
                    re.M) is not None and "gnss sky 32 32" in got, str(got))
    mark = len(text_of(qlog))
    got = con.run(f"{usb} all --rate 10 --hz 25 --seconds 4", 180) or []
    text = "\n".join(got)
    rx = re.search(r"^hackrf rx 10 100 ([\d.]+) ([\d.]+) ([\d.]+)$", text,
                   re.M)
    speed = re.search(r"^proxmark speed (\d+)$", text, re.M)
    nav = re.search(r"^gnss (\d+) (\d+) 1 ", text, re.M)
    check("... and all three at once: 10 MSps from the HackRF, the "
          "Proxmark's speed test, 25 solutions a second",
          rx is not None and float(rx.group(1)) > 5 and speed is not None and
          nav is not None and int(nav.group(1)) > 400 and
          wait_text(qlog, r"hackrf: received .* at 10 MSps", 5, mark),
          str(got))
    if rx and speed and nav:
        said = re.findall(r"hackrf: received (.*)", text_of(qlog)[mark:])
        print(f"      (the HackRF {rx.group(3)} MB/s of 20, the Proxmark "
              f"{int(speed.group(1)) / 1e3:.0f} kB/s, the receiver "
              f"{int(nav.group(2)) / 4e3:.0f} kB/s; {said[-1:]})")
    up = guest_uptime(con)
    con.run(f"{usb} python 'import machine; machine.reset()' > /dev/null 2>&1"
            " & sleep 1; " + seen.format(0) + "; kill %1 2>/dev/null; for i in "
            "$(seq 60); do ls /dev/serial/by-id | grep -q MicroPython && "
            "break; sleep 0.5; done", 120)
    got = con.run(f"{usb} list | grep '^1-1.1'", 60) or []
    later = guest_uptime(con)
    check("... its RP2350 reset (machine.reset()): its pins let go, so both "
          "radios lose their supply; MicroPython back on USB, Linux up all "
          "along", [x.strip() for x in got if x.startswith("1-1.1")] == hub
          and up is not None and later is not None and later[0] > up[0],
          str(got))
    return con


def log_checks(check, d):
    k = text_of(d / "linux.log")
    bad = re.findall(r"Oops|Kernel panic|BUG: |Unable to handle kernel|"
                     r"rcu: INFO", k)
    check("no oops, panic or RCU stall in the kernel's log", not bad,
          ", ".join(sorted(set(bad))))
    # the warnings that were the emulator's own (log 96): the DDR blob's
    # word (the DRAM's kind), the UFS's clock gating wait, the GMACs' CSR
    # clock; and a DMA channel stopped (log 183)
    mine = re.findall(r"unsupported memory type|Undefined ref clk gating|"
                      r"clk_csr value out of range|dma-pl330.*Reset Channel",
                      k)
    check("none of the warnings that were the emulator's (the DRAM's kind, "
          "the UFS's clock gating wait, the GMACs' CSR clock, a DMA channel "
          "reset)", not mine, ", ".join(sorted(set(mine))))
    check("no crash in the MCU's log", not st.CRASH.search(st.log_text(d)))
    late = k.count("Interrupt latency")
    print(f"      (the SD driver's interrupt-latency warnings: {late})")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true",
                    help="keep the device (devices/linux-PID) afterwards")
    ap.add_argument("--fresh", action="store_true",
                    help="a first boot, from the build's image, whatever "
                    "card is kept; keep that one instead")
    ap.add_argument("--uboot", action="store_true",
                    help="the boot through U-Boot instead (run --uboot), "
                    "from the kept card")
    ap.add_argument("--mcu-update", action="store_true",
                    help="the MCU's firmware updated from Flipper OS instead, "
                    "from the kept card (needs passt)")
    ap.add_argument("--lora", action="store_true",
                    help="the LoRa module on the GPIO header instead (run "
                    "--lora: Meshtastic's firmware, scripts/fetch_lora.py), "
                    "from the kept card (needs passt)")
    ap.add_argument("--module", action="store_true",
                    help="a module of one's own on the GPIO header instead "
                    "(run --module examples/module-hub.json, MicroPython on "
                    "its RP2350: scripts/fetch_module.py), from the kept "
                    "card (needs passt)")
    ap.add_argument("--maskrom", action="store_true",
                    help="a blank device's boot ROM in its USB download "
                    "instead (run --uboot, the maskrom protocol over USB/IP)")
    ap.add_argument("--loader", type=pathlib.Path,
                    help="with --maskrom: a Rockchip loader to download-boot "
                    "(the Flipper OS installer's installer-falcon-loader.bin)")
    ap.add_argument("--out", help="where the screenshots go "
                    "(default: a new folder in the system's temp)")
    ap.add_argument("--memory", type=int, choices=sorted(MODELS),
                    default=4, metavar="GB",
                    help="the device's model (run --memory): 4 GB of DRAM "
                    "and a 64 GB UFS unless told, 8 GB, or 16 GB and a "
                    "128 GB UFS")
    ap.add_argument("--board", choices=("f1", "f2"),
                    help="the board (run --board): f2, rev. F0B1C2 (the "
                    "default), or f1, rev. F0B0C1, each with the newest MCU "
                    "firmware for it")
    args = ap.parse_args()
    global MEMORY_GB, UFS_GB
    MEMORY_GB, UFS_GB = args.memory, MODELS[args.memory]

    if args.loader and not (args.maskrom and args.loader.is_file()):
        sys.exit("--loader: a file, with --maskrom")
    if os_build() is None and not args.maskrom:
        sys.exit("no Flipper OS build: run scripts/fetch_os.py")
    name = f"linux-{os.getpid()}"
    d = ROOT / "devices" / name
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="fo-linux-"))
    out.mkdir(parents=True, exist_ok=True)
    if d.exists():
        sys.exit(f"{d} is there already")
    first_boot = args.fresh or not template_ok()
    if (args.uboot or args.mcu_update or args.lora or args.module) and \
            first_boot:
        sys.exit("--uboot, --mcu-update, --lora, --module: from a kept card "
                 "(run the check without them first)")
    if args.module and not list((ROOT / "firmware" / "module").glob(
            "micropython-*.uf2")):
        sys.exit("--module: no firmware for the module: run "
                 "scripts/fetch_module.py")
    if args.lora and not list((ROOT / "firmware" / "lora").glob(
            "meshtastic-pico2-*.uf2")):
        sys.exit("--lora: no firmware for the module: run "
                 "scripts/fetch_lora.py")
    kept = TEMPLATE / "sd.img.new"
    d.mkdir(parents=True)
    if not first_boot and not args.maskrom:
        copy_card(TEMPLATE / "sd.img", d / "sd.img")
    net = shutil.which("passt") is not None     # (QEMU's network backend)
    print("a blank device, its boot ROM's USB download" if args.maskrom else
          f"{'a first boot' if first_boot else 'from the kept card'}, "
          f"Flipper OS build {os_build()}, "
          f"{'a network on Ethernet port 1' if net else 'no passt: no network'}",
          flush=True)
    check = st.Checks()
    t0 = time.time()
    # the getty on the USB gadget's serial port is masked: with no computer
    # on the gadget, its setup blocks while it holds the console's lock,
    # and the console's getty may then never start (Flipper OS's OS-02,
    # docs/FIRMWARE_BUGS.md; 2 boots of 19 here). The audio codec's sound
    # goes to the device's audio.wav.
    mic_wav(d / "mic.wav")
    mask = ["--kernel-args", "systemd.mask=serial-getty@flipserial0.service"]
    if (args.mcu_update or args.lora or args.module) and not net:
        sys.exit("--mcu-update, --lora, --module: Flipper OS fetches over "
                 "the network: passt is needed")
    port = st.free_port()
    run = [sys.executable, str(st.LAUNCHER), "run", "-n", name, "--detach",
           "--linux"] + (["--uboot", "--usbip", str(port), "--modem"]
                         if args.uboot else
                         mask + ["--net"] if args.mcu_update else
                         mask + ["--net", "--lora"] if args.lora else
                         mask + ["--net", "--gnss", "52.52,13.405,34",
                                 "--module", str(ROOT / "examples" /
                                                 "module-hub.json")]
                         if args.module else mask + [
           "--audio", str(d / "audio.wav"), "--mic", str(d / "mic.wav"),
           "--speaker", str(d / "speaker.sbc"), "--ufs-factory",
           "--nvme", "--hdmi", "--lan"] +
           (["--net", "--wifi"] if net else []))
    if args.maskrom:                    # (no card: the launcher's blank one)
        port = st.free_port()
        run = [sys.executable, str(st.LAUNCHER), "run", "-n", name,
               "--detach", "--uboot", "--usbip", str(port)]
    run += ["--memory", str(args.memory)]
    if args.board:
        run += ["--board", args.board]
    if subprocess.run(run).returncode:
        sys.exit("the device did not start")
    lan_host = web = air = None
    if args.mcu_update:                 # (the MCU's own image, to be fetched)
        uf2 = pathlib.Path(json.loads((d / "firmware.json").read_text())["uf2"])
        fw = uf2.with_name(uf2.name.replace("-recovery-", "-firmware-"))
        if fw == uf2 or not fw.exists():
            subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n",
                            name], stdout=subprocess.DEVNULL)
            sys.exit(f"--mcu-update: no update image beside {uf2.name} (CI's "
                     "flipper-one-mcu-TARGET-firmware-*.uf2, a "
                     "try-before-you-buy image, next to its "
                     "-recovery- one)")
        port = 18000 + os.getpid() % 1000
        web = subprocess.Popen(
            [sys.executable, "-m", "http.server", "--bind", "127.0.0.1",
             str(port), "--directory", str(fw.parent)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    elif args.lora:                     # (the module's air, and a mesh)
        air = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "lora_air.py"), "-n", name],
            stdout=open(d / "air.log", "w"), stderr=subprocess.STDOUT)
    elif not (args.uboot or args.maskrom or args.module):
        # (port 2's other end)
        lan_host = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "lan_host.py"), "-n", name],
            stdout=open(d / "lan.log", "w"), stderr=subprocess.STDOUT)
    def off():
        if first_boot and not check.failed:
            TEMPLATE.mkdir(parents=True, exist_ok=True)
            kept.unlink(missing_ok=True)
            copy_card(d / "sd.img", kept)

    try:
        if args.maskrom:
            maskrom_checks(check, d, out, port, args.loader)
        elif args.uboot:
            uboot_checks(check, d, out, port, net)
        elif args.mcu_update:
            mcu_update_checks(check, d, out, port, fw)
        elif args.lora:
            lora_checks(check, d)
        elif args.module:
            module_checks(check, d)
        else:
            checks(check, d, out, first_boot, off, net)
        log_checks(check, d)
    finally:
        for p in (lan_host, web, air):
            if p:
                p.terminate()
        subprocess.run([sys.executable, str(st.LAUNCHER), "stop", "-n", name],
                       stdout=subprocess.DEVNULL)
    if kept.exists():
        if check.failed:
            kept.unlink()
        else:
            kept.replace(TEMPLATE / "sd.img")
            (TEMPLATE / "card.json").write_text(json.dumps(
                {"build": os_build(),
                 "made": time.strftime("%Y-%m-%d %H:%M:%S")},
                indent=1) + "\n")
            print(f"kept its card: {TEMPLATE.relative_to(ROOT)}/sd.img")
    if not args.keep and d.is_dir() and d.name.startswith("linux-"):
        shutil.rmtree(d)
    print(f"{'PASS' if not check.failed else 'FAIL'}: "
          f"{check.failed} failed, {time.time() - t0:.0f} s; "
          f"screenshots in {out}")
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
