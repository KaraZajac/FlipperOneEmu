# Booting, installing and updating

## Through U-Boot

`run --linux` starts Flipper OS's kernel directly. `run --linux --uboot` boots it as the
device does, through U-Boot from the card: its boot menu on the Flipper's screen (the pad's
up, down and OK pick a profile and kernel; hold a key a moment, U-Boot is slow here), the
entry's own options, KASLR and with it KPTI (about two minutes to the login here).

`s` on Linux's console at power-on stops it at U-Boot's shell, where `rockusb 0 mmc 0`
makes USB0 a Rockusb device with the card behind it. With `--usbip 3240`, Rockusb's Loader
mode is then reachable from this PC, as rockusb's `rl` and `wl`:

```sh
scripts/fo_rockusb.py --port 3240 read 0 8 FILE   # or: write START FILE
```

Flipper OS 2512 and later have a U-Boot without its boot menu, which never boots by itself
(OS-12 in [FIRMWARE_BUGS.md](FIRMWARE_BUGS.md)); from its shell `bootflow select` and
`bootflow boot` boot an entry.

On a slow or busy PC a boot through U-Boot can stop at "Press Enter to continue": the card
took longer to show up than the 90 s systemd gives it. Press Enter on Linux's console, and
it goes on. (`run --linux` alone gives it five minutes.)

## A new device: the MaskROM and the installer

`run --uboot` (without `--linux`) boots the device's own storage, as its boot ROM does: the
UFS's boot LU once Flipper OS is installed, or else the microSD card. With neither (a new
device), or with the MCU's Maskrom, it waits in its MaskROM, USB0 a USB device (2207:350e)
for a download. So does it after Flipper OS's `sudo systemctl reboot
--reboot-argument=maskrom`, as on the device.

From there, Flipper OS installs onto it as Flipper's docs do it, over USB/IP (`run --uboot
--usbip 3240 --net`, and a computer plugged in: Ctrl+Shift+U in the window):

```sh
scripts/fo_rockusb.py --port 3240 download-boot installer-falcon-loader.bin  # rockusb's
```

The installer starts on the Flipper's screen (the pad, OK, Back). It provisions the UFS,
installs Flipper OS on it and updates the MCU's firmware over I2C, and the boot ROM then
boots the UFS. `fo_rockusb.py list` finds the device, and `sudo scripts/usbip_attach.py`
gives it to the real rockusb instead. `run --installer FIT --net` starts the installer
directly, as rockusb's download-boot does (its `installer-falcon.itb`, from
dl-linux-images.flipp.dev/falcon-installer/, BUILD/flipper-one/).

Rockchip's own loader works too (rkbin's, its usbplug): the machine plays the usbplug, with
Rockusb's Loader mode on USB0 and the UFS's LU 0 behind it (`switch-storage sd`: the
card):

```sh
scripts/fo_rockusb.py --port 3240 download-boot rk3576_loader.bin
scripts/fo_rockusb.py --port 3240 flash-info           # rkdeveloptool's rfi
scripts/fo_rockusb.py --port 3240 read START COUNT FILE  # ... rl (write START FILE: wl)
scripts/fo_rockusb.py --port 3240 switch-storage sd    # the card instead of the UFS
scripts/fo_rockusb.py --port 3240 write-bmap IMAGE.img.zst  # Flipper OS's image, as its bmap maps it
scripts/fo_rockusb.py --port 3240 reset [maskrom]      # ... rd [3]
```

`fo_rockusb.py` has the rest of rockusb's commands too (`list`, `chip-info`, `flash-id`,
`capability`, `storage`, `download-sram`, `download-ddr`); its head says what each does.

## Updating the MCU firmware

- **From Flipper OS,** as on the device: a `.uf2` written to
  `/sys/class/firmware/flipper-one-mcu/data` (`loading` 1, then 0) goes to the MCU over
  I2C, and Linux's next reboot boots it.
- **As picotool does:** after the CLI's `power boot` (or `run --bootsel`), with a computer
  plugged in (Ctrl+Shift+U):

  ```sh
  scripts/fo_picoboot.py --port 3240 load FIRMWARE.uf2 --reboot
  ```

- **Your own build:** [MCU_FIRMWARE.md](MCU_FIRMWARE.md).
