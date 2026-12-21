# Getting started

FlipperOneEmu runs on Linux (x86-64). It builds its own QEMU and fetches the firmware it
runs: the MCU firmware from Flipper Devices' builds, the RP2350's boot ROM from Raspberry
Pi's releases, and Flipper OS from Flipper's image builds. None of these are part of this
repository.

## Set up

```sh
scripts/setup_qemu.sh        # QEMU 11.1.3, its patches and this machine (about 6 minutes)
scripts/fetch_firmware.py    # the MCU firmware's newest build, and the RP2350 boot ROM
scripts/fetch_os.py          # a Flipper OS build (2 GB), for the Linux side
```

`setup_qemu.sh --build` rebuilds QEMU after a change to the machine. `fetch_os.py` needs
`zstd` and `btrfs-progs`, and takes `--build N` for a build other than the newest;
`fetch_firmware.py --build 0.2.0` takes a release's MCU firmware. The window needs
PySide6, and the network options need [passt](https://passt.top/) (podman installs it).

## The window

```sh
./flipperoneemu gui                   # the MCU alone: its own screens
./flipperoneemu gui --linux           # the whole device: Flipper OS on the RK3576 too
./flipperoneemu gui --linux --cpus 4  # ... on four of its eight cores (quicker here)
./flipperoneemu gui --linux --net --wifi  # ... on this PC's network, an access point near it
./flipperoneemu gui --uboot           # ... through U-Boot, as the device boots
```

The window starts a device, `devices/one` (or `-n NAME`), and draws a Flipper One around
its screen: this project's own drawing, measured from the device's published renders (it is
not Flipper Devices' artwork). Click its buttons, or use the keyboard:

| Key | On the Flipper One |
|---|---|
| Arrows, Enter | The pad |
| Backspace or Esc | Back |
| F1 to F5 | The soft keys: Esc, View, Power, Edit, Run |
| Tab | App Switcher |
| Space | PTT |
| Drag on the touchpad | The touchpad |
| Ctrl+U | A charger plugged into the USB-C port |
| Ctrl+Shift+U | A computer plugged into the USB-C port |
| Ctrl+Alt+U | A USB PD charger plugged into the USB-C port (Device > The USB-C port has what it offers) |

The Device menu also plugs a monitor into the HDMI port, and sets the temperature around
the device (the battery's, and what the RK3576 warms from: at 85 °C Linux slows its cores,
at 110 °C it cannot run).

At its start the MCU firmware powers the Linux side and shows its screen, as the device
does. Without `--linux` nothing runs on the RK3576, so after a few seconds the screen says
"CPU not responding": Power opens the Flipper OS menu, and Stop there turns the Linux side
off and brings the MCU's own home screen. With `--linux` the RK3576 starts when the MCU
switches its power on, and Flipper OS's interface, FlipCTL, takes the screen. It reaches its
login in a minute or two (QEMU emulates eight cores).

## Without the window

```sh
./flipperoneemu run --linux --net --detach   # a device in the background
./flipperoneemu shot screen.png --zoom 3     # the Flipper's screen as a picture
./flipperoneemu key view                     # a key on its front panel
./flipperoneemu console                      # Linux's console (Ctrl-] leaves)
./flipperoneemu stop
```

[USAGE.md](USAGE.md) has every option and command, and [HARDWARE.md](HARDWARE.md) what the
emulated Flipper One has.
