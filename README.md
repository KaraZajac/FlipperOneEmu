# FlipperOneEmu

Run the [Flipper One](https://flipper.net/pages/flipper-one)'s real firmware on your PC.

<p align="center">
  <img src="docs/images/window.png" alt="The emulator's window: a Flipper One running Flipper OS, FlipCTL on its screen" width="820">
</p>

The Flipper One is two computers in one case: a Raspberry Pi RP2350 that runs the screen,
buttons, LEDs, battery and power, and a Rockchip RK3576 that runs Flipper OS (Debian).
FlipperOneEmu is one QEMU machine with both chips, running their firmware unmodified: the
MCU firmware as Flipper Devices builds it, the RP2350's own boot ROM, and Flipper OS's
published images.

It is the sibling of [FlipperZeroEmu](https://github.com/KaraZajac/FlipperZeroEmu), which
does the same for the Flipper Zero. It is not made by Flipper Devices.

## What runs

- **Both chips:** the MCU firmware with its screens, buttons, touchpad, LEDs, haptics,
  battery and charger; Flipper OS with FlipCTL on the Flipper's screen.
- **The radios:** Wi-Fi and Bluetooth, the SDR, a 5G modem and LoRa, with shared airs that
  several emulated Flipper Ones can use at once.
- **Modules of your own** on the GPIO port, before there is hardware: a USB hub with a
  HackRF, a Proxmark, a GNSS receiver and a controller that runs your firmware.
- **Everything around them:** microSD, UFS and NVMe storage, Ethernet, USB and the board's
  hub, a USB PD charger (with PPS) for the USB-C port, HDMI, sound, and booting and
  installing as the device does.

<table>
  <tr>
    <td width="50%"><img src="docs/images/mcu-home.png" alt="The MCU firmware's home screen"></td>
    <td width="50%"><img src="docs/images/flipctl.png" alt="FlipCTL's home screen on Flipper OS"></td>
  </tr>
  <tr>
    <td align="center">The MCU firmware's own home screen</td>
    <td align="center">Flipper OS: FlipCTL's home screen</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/5g-modem.png" alt="FlipCTL's 5G Modem page: the emulated Quectel RM520N-GL on its network"></td>
    <td width="50%"><img src="docs/images/wifi.png" alt="FlipCTL's Wi-Fi list: the emulator's four access points"></td>
  </tr>
  <tr>
    <td align="center">The 5G modem on its network</td>
    <td align="center">Wi-Fi: the access points near it</td>
  </tr>
</table>

## Quick start

```sh
scripts/setup_qemu.sh        # build QEMU with this machine (about 6 minutes)
scripts/fetch_firmware.py    # the MCU firmware and the RP2350 boot ROM
scripts/fetch_os.py          # a Flipper OS build (2 GB)
./flipperoneemu gui --linux  # the window, with Flipper OS running
```

## Documentation

| | |
|---|---|
| [Getting started](docs/GETTING_STARTED.md) | Setting up, the window and its keys |
| [Using the launcher](docs/USAGE.md) | Every option and command |
| [What is emulated](docs/HARDWARE.md) | The hardware, part by part |
| [Radios](docs/RADIOS.md) | Wi-Fi, Bluetooth, the SDR, the 5G modem and LoRa |
| [A module of your own](docs/MODULES.md) | USB devices and a controller on the GPIO port, and what its USB carries |
| [Booting and installing](docs/BOOTING.md) | U-Boot, the MaskROM, the installer, firmware updates |
| [Making apps](docs/APPS.md) | FlipCTL's apps in the emulator |
| [Your own MCU firmware](docs/MCU_FIRMWARE.md) | Running a firmware you built |
| [Checks](docs/TESTING.md) | The test scripts |
| [Developing](docs/DEVELOPING.md) | The code's layout, the QEMU patches, and how it was built |

## Status

It runs Flipper's newest builds, checked as they come out: the MCU firmware
dev-23122026-37a0fa93 (and the release 0.2.0) and Flipper OS build 2532.
[Firmware bugs](docs/FIRMWARE_BUGS.md) lists the bugs in them that the emulator turned up.

## Community

Questions and ideas are welcome in this project's thread in [The Abyss](https://discord.gg/TGh8Ww2acj), my Discord server for cybersecurity, geopolitics, elections and privacy.

## License

BSD-3-Clause ([LICENSE](LICENSE)). The firmware the emulator runs is not part of this
repository: the MCU firmware (MIT, some files GPL-3.0) and Flipper OS come from Flipper
Devices' builds, the RP2350 boot ROM from Raspberry Pi's releases. The window's drawing of
the Flipper One is this project's own, not Flipper Devices' artwork.
