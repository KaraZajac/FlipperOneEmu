# Using the launcher

Everything goes through `./flipperoneemu`. A device is a folder, `devices/NAME` (`one`
unless `-n NAME` says otherwise): the MCU's flash (made from the newest recovery `.uf2` the
first time, and written to as the firmware writes its flash), its microSD card, UFS and
other disks, its sockets, QEMU's log, and `mcu.log`, what the MCU firmware writes to its
log UART (a PIO program on GPIO41).

```sh
./flipperoneemu gui [-n NAME] [--linux]   # the window; it starts the device too
./flipperoneemu run [-n NAME] [--detach]  # a device without the window
./flipperoneemu status | stop [-n NAME]
```

## Starting a device

`run` takes these; `gui` takes the most used of them (`--linux`, `--uboot`, `--cpus`,
`--net`, `--wifi`).

### The MCU

| Option | What it does |
|---|---|
| `--board f1` | The older board, rev. F0B0C1, with the MCU firmware's build for it. Without it, f2: rev. F0B1C2, the firmware's default |
| `--uf2 FILE` | A flash made anew from this recovery `.uf2`, such as your own build: [MCU_FIRMWARE.md](MCU_FIRMWARE.md) |
| `--bootsel` | Started with BOOTSEL held: the boot ROM's USB boot |
| `--usbip PORT` | Its USB given to this PC over USB/IP: `sudo scripts/usbip_attach.py` attaches it (with Flipper OS running, its USB gadget) |
| `--gdb PORT` | A gdb server, for `./flipperoneemu gdb` |
| `--detach` | Start the device and return |

### Flipper OS

| Option | What it does |
|---|---|
| `--linux [BUILD]` | Flipper OS on the RK3576, from the build's image on the device's microSD card (`devices/NAME/sd.img`). Its UFS (`devices/NAME/ufs*.img`) stays blank until the installer fills it |
| `--uboot` | Through U-Boot from that card, as the device boots: [BOOTING.md](BOOTING.md) |
| `--installer FIT` | The Flipper OS installer, as it starts from the MaskROM: [BOOTING.md](BOOTING.md) |
| `--cpus N` | Linux on N of its eight cores (4 is quicker here) |
| `--memory 8` or `16` | The model with 8 GB of DRAM, or with 16 GB and a 128 GB UFS (4 GB and 64 GB unless told). A device keeps its model (`devices/NAME/model.json`) |
| `--ufs-factory` | A new device's UFS as its maker ships it: one LU, its boot feature off, until the installer provisions it |
| `--kernel-args 'ARGS'` | More on the kernel's command line. `systemd.mask=serial-getty@flipserial0.service` avoids Flipper OS's OS-02 ([FIRMWARE_BUGS.md](FIRMWARE_BUGS.md)) |
| `--ssh 2222` | This PC's port 2222 to its SSH: `ssh -p 2222 user@127.0.0.1` (set a password with `passwd` on its console first) |
| `--deep-idle` | The cores' power-down idle state that the device's tree has. Dropped otherwise: QEMU runs it as a WFI, and without it QEMU idles at a third of a host CPU |

### Networks

| Option | What it does |
|---|---|
| `--net` | Its first Ethernet port on this PC's network: DHCP, DNS and the internet through NAT (passt) |
| `--wifi` | An access point near it, on this PC's network: [RADIOS.md](RADIOS.md#wi-fi) |
| `--wifi-psk PASSPHRASE` | The access point's passphrase (`flipperone` unless told) |
| `--wifi-air` | A shared Wi-Fi air, for other emulated Flipper Ones and scripted clients: [RADIOS.md](RADIOS.md#a-shared-wi-fi-air) |
| `--bt-air` | A shared Bluetooth LE air: [RADIOS.md](RADIOS.md#bluetooth) |
| `--lan` | A cable in its second Ethernet port, to a LAN at `devices/NAME/lan.sock` (QEMU's stream netdev). A VM joins it with `-netdev stream,addr.type=unix,addr.path=...`; `scripts/lan_host.py` is a host there (the LAN's DHCP server and gateway, or with `--client` a client of the Flipper's) |

### Peripherals

| Option | What it does |
|---|---|
| `--hdmi` | A monitor with speakers in the HDMI port: Linux lights it at 1280x720 with its console on it, and Flipper OS (build 2531 on) may play its sound there |
| `--vnc 5901` | ... and its picture, live, to a VNC viewer at 127.0.0.1:5901 |
| `--audio FILE.wav` | The sound Flipper OS plays, by the codec or the HDMI monitor, into a WAV file. `--audio pc`: on this PC's sound, live (PipeWire) |
| `--mic FILE.wav` | What its internal microphone hears: a WAV file (16-bit PCM), looped |
| `--speaker FILE.sbc` | What the Bluetooth speaker near it plays (A2DP), as raw SBC: `ffmpeg -f sbc -i FILE.sbc out.wav` |
| `--nvme [FILE.img]` | An NVMe SSD in the M.2 slot (a blank 256 GB sparse image unless told). Not with `--modem`: the slot holds one card |
| `--modem` | The 5G modem in the M.2 slot: [RADIOS.md](RADIOS.md#the-5g-modem) |
| `--gnss LAT,LON[,ALT]` | Where the modem's GNSS receiver is, or a module's (Greenwich unless told) |
| `--lora [FILE.uf2]` | The LoRa module on the GPIO header: [RADIOS.md](RADIOS.md#lora) |
| `--module [FILE.json]` | A module of your own there: a USB hub with a HackRF Pro, a Proxmark 5, a GNSS receiver, an RP2350 with your firmware. `--module hackrf,proxmark,gnss` for the devices alone: [MODULES.md](MODULES.md) |
| `--sdr-scene FILE`, `--sdr-speed SHARE` | What the SDR hears (and a module's HackRF), and how fast its clock runs: [RADIOS.md](RADIOS.md#sdr) |

## Talking to a running device

```sh
./flipperoneemu console [-n NAME] [CMD]  # Linux's console (the RK3576's UART0); Ctrl-] leaves
./flipperoneemu console --usb            # Flipper OS's serial port on its USB gadget
./flipperoneemu console --uart4          # the UART between the chips, watched
./flipperoneemu cli [-n NAME] [CMD]      # the MCU firmware's CLI (UART1); Ctrl-] leaves
./flipperoneemu cli --usb                # ... on its USB serial port (a computer plugged in)
./flipperoneemu log [-n NAME]            # the MCU firmware's log, from its RTT buffer
./flipperoneemu where [-n NAME]          # where each core is: its PC and function
./flipperoneemu gdb [-n NAME] [--linux]  # gdb on a device run with --gdb PORT
./flipperoneemu shot FILE.png [--zoom N] # the Flipper's screen as a picture
./flipperoneemu shot --hdmi FILE.png     # ... or what the HDMI port shows
./flipperoneemu key [-n NAME] KEY...     # front-panel keys
./flipperoneemu app ...                  # FlipCTL's apps: APPS.md
```

The keys are `up`, `down`, `left`, `right`, `ok`, `back`, the soft keys `esc`, `view`,
`power`, `edit` and `run`, `switch` (App Switcher) and `ptt`.

`gdb` has the MCU's two cores with the firmware's and the boot ROM's symbols; with
`--linux` the RK3576's two clusters too, as inferiors 2 and 3. `scripts/fo_rpc.py [-n
NAME] [--frames N] [--press KEY ...]` speaks the MCU firmware's RPC as a computer's app
does: its screen streamed to PNGs, its keys pressed (`--usb`: over USB).

QEMU's monitor is on `devices/NAME/monitor.sock` (`socat -
UNIX-CONNECT:devices/NAME/monitor.sock`): `device_add usb-kbd,bus=usb-bus.1` plugs a
keyboard into the USB-A port (the board's hub's port 1.2; 1.3 is USB-C2's, and 2.2 and 2.3
theirs at SuperSpeed, for a USB 3 device).

The window talks to a device over its front-panel link, [PANEL_LINK.md](PANEL_LINK.md),
which any program can use. [HOST_LINK.md](HOST_LINK.md) (`devices/NAME/host.sock`) lets a
program take the RK3576's place on its link to the MCU: the I2C registers (CPU state, LEDs,
haptics, input), the interrupt line, and the screen.

## QEMU by hand

The machine is `flipper-one`: `-M flipper-one,flash=FILE -bios bootrom-combined.bin`.
`bootsel=on` starts it with BOOTSEL held, `battery=N` sets the battery's charge (80 %
unless told), and `-d unimp,guest_errors` logs every access to what is not modelled yet.
