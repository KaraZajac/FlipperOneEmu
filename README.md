# FlipperOneEmu

Run the [Flipper One](https://flipper.net/pages/flipper-one)'s real firmware on your PC.
The Flipper One is two computers in one case: a Rockchip RK3576 that runs Flipper OS
(Debian), and a Raspberry Pi RP2350 that runs the screen, buttons, LEDs, battery and
power, and switches the RK3576 on. This is one QEMU machine with both chips. It runs their
unmodified firmware: the MCU firmware's `.uf2`/`.elf` as Flipper Devices builds it, the
RP2350's own boot ROM, and the Flipper OS image.

It is the sibling of [FlipperZeroEmu](https://github.com/KaraZajac/FlipperZeroEmu), which
does the same for the Flipper Zero.

**Status (2026-11-26): the whole Flipper One runs: its MCU firmware and Flipper OS,
with FlipCTL on the screen, and Flipper OS installs onto it as the docs do it.** The
RP2350's own boot ROM verifies the flash's partition table and starts the MCU firmware
on the emulated chip, whose OTP each device has as a chip leaves the factory (its own
random ID: the firmware's hardware UID), and which the firmware programs (`otp program
OTP1`: the board's block and the USB white label, BOOTSEL's USB then as the label has
it; the pages it locks stay locked). The firmware starts FreeRTOS, logs through its PIO UART, draws on
the screen in the window (over HSTX and DMA to the emulated JD9853 panel), lights the
backlight, answers on its CLI, and takes the window's buttons (through the control
bus's I2C expander) and touchpad (through its IQS7211E): its desktop, menus and
touchpad test work. Its haptic driver buzzes (the window shakes), its 17 LEDs light in
the window as it drives them, and its settings are kept in the flash across restarts.
Its main bus (I2C from a PIO program) reaches the main board's expander, which powers
the Linux side, the battery's gauge (the status bar shows its charge), its charger, the
system rail's current meter, the five power monitors on the Linux side's rails
(`power consumption`; the CPU rails follow how many cores run) and the USB-C port's
chips: the self-check finds every chip. A charger can be plugged into its USB-C port,
and the battery charges; a computer plugged in gets its USB serial port, also as a real
USB device on this PC (USB/IP), and the firmware can be updated as picotool updates it,
through the RP2350's boot ROM. Its `power reboot` power-cycles the board through the
charger, and its power off (ship mode) turns it off until a charger is plugged in;
after either, as on the device, Flipper OS stays off until the Power tab's Start
Flipper OS (the emulator itself starts as a device in use, Flipper OS on). The MCU's
Maskrom puts the RK3576 in its MaskROM (BOOT0), where its boot ROM takes a USB
download, as rockusb's download-boot sends one. The RK3576 (four Cortex-A53s and four
A72s) boots a published Flipper OS build from its image on an emulated microSD card, to
its login: its own kernel and device tree, Debian 13 under systemd, and FlipCTL, which
draws Flipper OS's interface on the Flipper's screen (its frames go over the display
SPI to the MCU firmware, which shows them) and answers its keys (which the MCU firmware
passes on over their I2C link). Its CPU clusters' clocks come from TF-A's SCMI
(cpufreq), its temperature sensors, calibrated from its OTP, read the chip warming as
its cores run, its SARADC reads the boot-order strap, the MCU's BOOT1 and the board's
revision (which U-Boot tells the board by). It has 4 GB of LPDDR5, or one of the
campaign's upgrades (`run --memory 8`, or `16` with a 128 GB UFS), which the DDR blob's
words give U-Boot and Linux. Its 64 GB UFS (UFS 2.2 on an HS-G3 link, new), provisioned
as the Flipper OS installer has it (a system LU, boot LUs A and B, recovery), is blank
until something is installed on it; or it comes as its maker ships it (`run
--ufs-factory`: one LU, its boot feature off), and the installer provisions it, as on
the device. Its two Ethernet ports have
their PHYs, and with `--net` the first is on this PC's network: DHCP, DNS, and the
internet through NAT. Its USB controllers come up, the second with the board's USB hub
on it (a CoreChips SL6341: its USB 2.0 and SuperSpeed hubs, the MT7921 at SuperSpeed on
its port 1; USB devices can be plugged into its USB-A and USB-C2 ports from QEMU's
monitor, and connect once the board gives them VBUS: USB-C2's when its mux sees them
and Linux turns it on), and with them its Type-C port, charger and battery: FlipCTL shows the charge,
the power flow and both temperatures. A computer plugged into the USB-C port while
Flipper OS runs reaches the RK3576, as on the device (the MCU switches the port's USB
to it with its rail), and enumerates Flipper OS's USB gadget at high speed: its serial
port's login on `devices/NAME/usb.sock`, and over USB/IP the whole gadget on this PC:
its network (NCM, with a DHCP server on Flipper OS's side), MTP and the serial port.
Its sound card (the NAU8822 codec on SAI2) plays, at 48 kHz: to a WAV file, to this PC's
own sound, live (PipeWire), or nowhere (`run --audio`); its microphones (the internal one, and a headset's in the jack) hear a
WAV file (`run --mic`). An NVMe SSD can be put in its M.2 slot (`run --nvme`), on
PCIe0, or a 5G modem (`run --modem`, below): the slot holds one card. A monitor can
be put in its HDMI port (`run --hdmi`): Linux lights it at 1280x720 with
its console on it, and `shot --hdmi` takes its picture. It reaches its login in about a
minute and a quarter (TCG emulates eight cores). The MCU switches the RK3576 on and off
as on the device: Flipper OS's power-off and reboot work, and so does the MCU's own
Stop. Its Wi-Fi and Bluetooth are the MT7921's, on USB1 while Linux unblocks its
rfkill: the chip takes its real firmware from mt7921u and btusb; NetworkManager has its
Wi-Fi (FlipCTL's Wi-Fi menu with it, the Wi-Fi LED lit once it joins) and BlueZ its
controller, whose scans find an LE beacon and a sensor near it, the sensor one that
BlueZ connects to (its GATT services: its battery, its heart rate), and a BR/EDR
speaker, which BlueZ pairs with (SSP, its services by SDP) and PipeWire plays to (A2DP,
SBC: what it plays to a file, `run --speaker`), setting its volume over AVRCP (logged in
the device's qemu.log). With `--wifi` an access point is near
it, on this PC's network (through passt): an open network and a WPA2 one on 2.4 GHz
(802.11n, 144.4 Mbit/s) and on 5 GHz (802.11ax on 80 MHz, 1200.9 Mbit/s) an open one
and a WPA3 one (SAE, management frames protected), which the Wi-Fi finds and joins,
from FlipCTL too; nothing else is ever found (no radio). In monitor mode, as FlipCTL
lends it to its Wi-Fi Scanner app, it hears the networks' clients at their work too (a
phone, a laptop that joins and leaves, a speaker, a tablet, a TV), each at its own
signal and rate and naming itself in its probes; the channel's survey is busy with
them. Lent to an SDR app (FlipCTL's `mt7921` claim), the chip is BirriaSDR's receiver,
as on the device: its program booted by the chip's ROM, I/Q at 10 to 80 MSps from 2.19
to 2.61 and 4.5 to 6.2 GHz, of a scene with carriers, the access point's Wi-Fi and an
analog FPV transmitter on F4, whose picture FlipCTL's FPV Receiver app shows (with
`run --sdr-speed 0.05`: its video's DSP is too much for the emulated CPU in real
time). With `--modem` a 5G modem is
in its M.2 slot, the 5G module's Quectel RM520N-GL, on the board's hub at USB 3 with
the module's five interfaces (DIAG, NMEA, two AT ports, QMI): ModemManager registers it
on a network of its own (LTE with an NR cell; NR alone on the air's 5G standalone
cells, which ModemManager follows), NetworkManager's calls on it reach this
PC's network (IPv4, through passt), its AT ports answer Quectel's commands, its GNSS
receiver gives a fix where `--gnss` puts it (NMEA on `ttyUSB1`, started as on the device:
ModemManager's gps-unmanaged), and FlipCTL's 5G Modem page shows it. Its DIAG port
(`ttyUSB0`) speaks Qualcomm's diagnostic protocol as the module's firmware does, and logs
what a program of this PC's plays as the network around it (`scripts/cell_air.py`: LTE's
and 5G standalone's RRC and NAS messages, a commute, an IMSI catcher, a 2G redirect, a 5G
catcher ...), which EFF's Rayhunter reads as it would a real modem's. With `--lora` the
LoRa module is on its GPIO header: an RP2350 of its own on the hub's USB 2.0 port 1,
running Meshtastic's firmware for the Pico 2 (until Flipper's own is published), with an
SX1262 on its SPI whose air a program of this PC's relays (`scripts/lora_air.py`: other
emulated Flippers' modules, and a small Meshtastic mesh of its own); from Flipper OS a
text goes out on EU_868's LongFast and the mesh's bot answers (`scripts/lora_mesh.py`,
Meshtastic's serial API on `ttyACM0`). It also boots as the device does, through U-Boot from the card (its boot menu
on the Flipper's screen; with KASLR, and so KPTI, about two minutes here), and Flipper
OS installs onto it as the docs do it: in its MaskROM, rockusb's download-boot of the
installer's loader (`scripts/fo_rockusb.py`, over USB/IP); the installer provisions the
UFS, installs Flipper OS and updates the MCU's firmware over I2C, and the boot ROM then
boots the UFS. Flipper OS updates the MCU's firmware as on the device, and Rockusb's
Loader mode (a Rockchip loader's usbplug, or U-Boot's rockusb) reads and writes the UFS
or the card from the PC. The RK3576's DisplayPort (over the USB-C port) and more come
next. [RESEARCH.md](RESEARCH.md) is the survey this starts from: the device, what
Flipper Devices publishes, and what emulating it takes. [PLAN.md](PLAN.md) is the order
of work; the MCU comes first. [docs/BRINGUP_LOG.md](docs/BRINGUP_LOG.md) is what was
found on the way.

## Trying it

```sh
scripts/setup_qemu.sh        # QEMU 11.1.3, its patches and this machine (about 6 minutes)
scripts/fetch_firmware.py    # the MCU firmware's newest build, and the RP2350 boot ROM
./flipperoneemu gui          # the window: it starts a device, devices/one
scripts/fetch_os.py          # a Flipper OS build (2 GB), for ...
./flipperoneemu gui --linux  # ... the whole device: Flipper OS on its RK3576 too
./flipperoneemu gui --linux --cpus 4  # ... on four of its eight cores
./flipperoneemu gui --linux --net --wifi  # ... on this PC's network: its Ethernet, and
                             # an access point near it (passt): FlipCTL's Network >
                             # Wi-Fi joins FlipperOneEmu, FlipperOneEmu-WPA2
                             # (passphrase flipperone) or, on 5 GHz,
                             # FlipperOneEmu-5G or FlipperOneEmu-WPA3 (the same)
./flipperoneemu gui --uboot  # ... through U-Boot, as the device boots: its boot menu on
                             # the screen, the pad to pick a profile
```

The window draws a Flipper One around the emulated screen, part by part where the device
has them: this project's own vector drawing, measured from the device's published renders
(it is not Flipper Devices' artwork, and the device's name stands where their wordmark
is), with its LEDs where the device has them. Click its buttons, or use the keyboard:
the arrows and Enter are the pad, Backspace or Esc is Back, F1 to F5 are the soft keys
(Esc, View, Power, Edit, Run), Tab is App Switcher, Space is PTT; drag on the touchpad;
Ctrl+U plugs a charger into the USB-C port, Ctrl+Shift+U a computer; the Device menu
also plugs a monitor into the HDMI port, and sets the temperature around it (the battery's, and what the RK3576 warms from: at
85 °C Linux slows its cores, at 110 °C it cannot run). It talks to the
emulator over a front-panel link, [docs/PANEL_LINK.md](docs/PANEL_LINK.md), which any program can use.
Another,
[docs/HOST_LINK.md](docs/HOST_LINK.md) (`devices/NAME/host.sock`), lets a program take
the RK3576's place on its link to the MCU: the I2C registers (CPU state, LEDs, haptics,
input), the interrupt line, and the screen: frames it sends go over the display's SPI
as Flipper OS sends them, and the MCU shows them.

At its start the MCU firmware powers the Linux side, as the device does, and shows its
screen. Without `--linux` nothing runs on the RK3576, so after a few seconds that screen
says "CPU not responding". Power opens the Flipper OS menu, and Stop there turns the
Linux side off and brings the MCU's own desktop. With `--linux` the RK3576 starts when
the MCU switches its power on, and Flipper OS's interface replaces that screen.

```sh
./flipperoneemu run [-n NAME] [--detach] [--gdb PORT]   # a device without the window
./flipperoneemu run --board f1 ...   # ... the older board, rev. F0B0C1, and the MCU
                                     # firmware's build for it (its f1 target; f2, rev.
                                     # F0B1C2, the firmware's default, unless told)
./flipperoneemu run --bootsel ...    # ... started with BOOTSEL held: the boot ROM's USB boot
./flipperoneemu run --usbip 3240 ... # ... its USB given to this PC: sudo scripts/usbip_attach.py
                                     # (with Flipper OS running, its USB gadget's)
scripts/fetch_os.py                  # a Flipper OS build: its kernel, initrd and device trees
./flipperoneemu run --linux --net ... # ... with its first Ethernet port on this PC's
                                     # network (NAT, through passt: installed with podman)
./flipperoneemu run --linux --wifi ... # ... and an access point near it, on this PC's
                                     # network (through passt): an open network,
                                     # FlipperOneEmu, a WPA2 one, FlipperOneEmu-WPA2
                                     # (passphrase flipperone, or --wifi-psk's), and on
                                     # 5 GHz (802.11ax) an open one, FlipperOneEmu-5G,
                                     # and a WPA3 one, FlipperOneEmu-WPA3 (the same
                                     # passphrase); its Wi-Fi (the MT7921) finds and
                                     # joins them: FlipCTL's Network > Wi-Fi, or nmcli
                                     # dev wifi connect
./flipperoneemu run --linux --wifi-air ... # ... a shared Wi-Fi air at
                                     # devices/NAME/wifi-air.sock: scripts/wifi_air.py is
                                     # the medium — a test network and reactive clients on it,
                                     # and other emulated Flipper Ones join too — so a frame one
                                     # puts on a channel the others on it hear. Run an AP on the
                                     # chip (hostapd/wpa_supplicant) and it beacons onto the air
                                     # and takes clients (toward injection, two Flippers red/blue).
                                     # Its networks open, WPA2 (--beacon-security wpa2),
                                     # WPA2-Enterprise (wpa2-eap: PEAP, EAP-TTLS) or WPA3
                                     # (wpa3: SAE, PMF; wpa3-transition, a downgrade's
                                     # target); its clients join a device's own AP too
                                     # (--client-psk, --client-wpa3, --client-eap). On a
                                     # network they speak IP as
                                     # Android, Windows and Apple do: DHCP, DNS, their
                                     # captive-portal checks, a portal's sign-in form
                                     # (--beacon-ip internet|portal; a device's own portal:
                                     # scripts/wifi_portal.py); `wifi_air.py --selftest`
./flipperoneemu run --linux --bt-air ... # ... a shared Bluetooth LE air at
                                     # devices/NAME/bt-air.sock: scripts/bt_air.py is the
                                     # medium — a scene of advertisers (an iPhone, AirPods,
                                     # an AirTag, iBeacon, Eddystone, Fast Pair, Swift Pair,
                                     # trackers; --spam a BLE spam) — and what one Flipper
                                     # advertises the others' scans hear (bt_sniff.py tells
                                     # each kind; `bt_air.py --selftest`)
./flipperoneemu run --linux --lan ... # ... and a cable in its second port, to a LAN at
                                     # devices/NAME/lan.sock (QEMU's stream netdev): a VM
                                     # joins it with -netdev stream,addr.type=unix,
                                     # addr.path=...; scripts/lan_host.py is a host there
                                     # (the LAN's DHCP server and gateway, or with
                                     # --client a DHCP client of the Flipper's)
./flipperoneemu run --linux --audio FILE.wav ...  # ... the sound Flipper OS plays, into
                                     # a WAV file (or a driver this QEMU has)
./flipperoneemu run --linux --audio pc ...  # ... or on this PC's sound, live: its
                                     # PipeWire (pw-play, scripts/fo_sound.py), with no
                                     # audio driver in QEMU
./flipperoneemu run --linux --mic FILE.wav ...  # ... and what its internal microphone
                                     # hears: a WAV file (16-bit PCM), looped
./flipperoneemu run --linux --modem ...  # ... and a 5G modem in the M.2 slot (a Quectel
                                     # RM520N-GL on the hub's port 4: ttyUSB0-3, QMI),
                                     # which ModemManager registers on its network; its
                                     # calls through passt; --gnss LAT,LON[,ALT]: where
                                     # its GNSS receiver is (Greenwich unless told)
scripts/cell_air.py -n NAME SCENARIO...  # the network around its modem, as its DIAG logs
                                     # it (--list: an attach, a commute, an IMSI catcher,
                                     # a 2G redirect ...); --qmdl FILE: as a QMDL file;
                                     # --listen SECONDS [--echo]: the modem's own SMS
./flipperoneemu run --linux --lora ...  # ... and the LoRa module on the GPIO header: an
                                     # RP2350 of its own (Meshtastic's firmware for the
                                     # Pico 2: scripts/fetch_lora.py once, or --lora
                                     # FILE.uf2; its flash devices/NAME/lora-flash.bin)
                                     # and an SX1262; Linux's ttyACM0 (1-1.1)
scripts/lora_air.py -n NAME [-n NAME2]  # its air: what one module sends the others hear,
                                     # and a Meshtastic mesh (a bot, a repeater) around
./flipperoneemu run --linux --speaker FILE.sbc ...  # ... what the Bluetooth speaker
                                     # near it plays (A2DP), raw SBC: ffmpeg -f sbc -i
                                     # FILE.sbc out.wav
./flipperoneemu run --linux --hdmi ...  # ... a monitor in the HDMI port (Linux lights it,
                                     # 1280x720, its console on it; the panel link's
                                     # `hdmi 1|0` plugs it in and out)
./flipperoneemu run --linux --hdmi --vnc 5901 ...  # ... and its picture, live, to a VNC
                                     # viewer at 127.0.0.1:5901
./flipperoneemu run --linux --nvme [FILE.img] ...  # ... an NVMe SSD in the M.2 slot,
                                     # its disk a raw image (devices/NAME/nvme.img: a
                                     # blank 256 GB, sparse, unless told); not with
                                     # --modem (one slot)
./flipperoneemu run --linux --kernel-args 'ARGS' ...  # ... with more on the kernel's
                                     # command line (systemd.mask=serial-getty@flipserial0.service
                                     # avoids Flipper OS's OS-02, docs/FIRMWARE_BUGS.md)
./flipperoneemu run --linux --ssh 2222 ...  # ... and this PC's port 2222 to its SSH:
                                     # ssh -p 2222 user@127.0.0.1 (set a password with
                                     # passwd on its console first, which logs in itself)
./flipperoneemu run --linux ...      # ... Flipper OS on the RK3576, from the build's
                                     # image on the device's microSD (devices/NAME/sd.img);
                                     # its UFS (devices/NAME/ufs*.img: LU 0, the boot LUs,
                                     # recovery) blank until the installer fills it
./flipperoneemu run --linux --ufs-factory ...  # ... a new device's UFS as its maker
                                     # ships it: one LU, its boot feature off, until the
                                     # installer provisions it (its Reprovision UFS)
./flipperoneemu run --linux --memory 16 ...  # ... the model with 16 GB of DRAM and a
                                     # 128 GB UFS (or 8: 8 GB and 64 GB; 4 GB and 64 GB
                                     # unless told); a device keeps its model
                                     # (devices/NAME/model.json), the UFS's size its own
./flipperoneemu run --linux --cpus 4 ...  # ... on four of its eight cores (the device has
                                     # eight; here both boot to the login in some 70-110 s,
                                     # since QEMU patches 0019-0022)
./flipperoneemu run --linux --deep-idle ...  # ... with the cores' power-down idle
                                     # state (cpu-sleep) that the device's tree has; the
                                     # machine drops it otherwise: QEMU's PSCI runs it as a
                                     # WFI, and without it QEMU idles at a third of the host
                                     # CPU, an IPI to an idle core a quarter as slow
./flipperoneemu run --linux --uboot ...  # ... through U-Boot from that card, as on the
                                     # device: its boot menu on the Flipper's screen (the
                                     # pad's up, down and OK pick a profile and kernel; hold
                                     # a key a moment, U-Boot is slow here), the entry's own
                                     # options (KASLR too, as on the device, and with it
                                     # KPTI, whose flips at each entry to the kernel keep
                                     # QEMU's TLB since patch 0024);
                                     # `s` on the console at power-on stops it at
                                     # U-Boot's shell, where `rockusb 0 mmc 0` makes USB0 a
                                     # Rockusb device, the card behind it (with --usbip 3240:
scripts/fo_rockusb.py --port 3240 read 0 8 FILE | write START FILE  # Rockusb's Loader
                                     # mode, as rockusb's rl and wl, over USB/IP)
./flipperoneemu run --installer FIT --net  # the Flipper OS installer, as rockusb's
                                     # download-boot starts it from the MaskROM: its
                                     # installer-falcon.itb (dl-linux-images.flipp.dev/
                                     # falcon-installer/, BUILD/flipper-one/), the machine
                                     # as SPL in Falcon mode. Its interface on the screen
                                     # (the pad, OK, Back): it installs Flipper OS on the
                                     # UFS, and the MCU's firmware
./flipperoneemu run --uboot          # ... a device's own storage, as its boot ROM boots
                                     # it: the UFS's boot LU (once installed), or else the
                                     # microSD card; with neither (a new device), or with
                                     # the MCU's Maskrom, it waits in its MaskROM, USB0 a
                                     # device (2207:350e) for a USB download (so it does
                                     # after Flipper OS's `sudo systemctl reboot
                                     # --reboot-argument=maskrom`, as on the device):
scripts/fo_rockusb.py --port 3240 download-boot installer-falcon-loader.bin  # rockusb's,
                                     # over USB/IP (`run --uboot --usbip 3240 --net`, a
                                     # computer plugged in: Ctrl+Shift+U): the installer
                                     # starts, the docs' way (`list` finds the device;
                                     # sudo scripts/usbip_attach.py: the real rockusb)
scripts/fo_rockusb.py --port 3240 download-boot rk3576_loader.bin  # ... or Rockchip's
                                     # own (rkbin's, its usbplug): the machine plays the
                                     # usbplug, Rockusb's Loader mode on USB0, the UFS's
                                     # LU 0 behind it (`switch-storage sd`: the card);
                                     # then read, write, flash-info, reset [maskrom]
                                     # (rkdeveloptool's rl, wl, rfi, rd [3]), and
                                     # write-bmap: Flipper OS's image (.img.zst) as its
                                     # bmap maps it, onto the card (switch-storage sd),
                                     # which then boots
./flipperoneemu console [-n NAME] [CMD]  # Linux's console (the RK3576's UART0); Ctrl-] leaves
./flipperoneemu console --usb ...    # ... Flipper OS's serial port on its USB gadget
./flipperoneemu console --uart4 ...  # ... the UART between the chips, watched: what
                                     # Linux sends on it (its ttyS1), which the MCU's
                                     # UART0 receives (the CLI's `uart_echo start`
                                     # answers it), and typing to Linux there
                                     # (a computer plugged in: Ctrl+Shift+U)
                                     # The MCU's firmware from Flipper OS, as on the
                                     # device: a .uf2 written to /sys/class/firmware/
                                     # flipper-one-mcu/data (loading 1, then 0) goes to the
                                     # MCU over I2C; Linux's next reboot boots it
socat - UNIX-CONNECT:devices/NAME/monitor.sock  # QEMU's monitor: device_add usb-kbd,bus=usb-bus.1
                                     # plugs a keyboard into the USB-A port (the board's
                                     # hub's port 1.2; 1.3 is USB-C2's, and 2.2 and 2.3
                                     # theirs at SuperSpeed, for a USB 3 device)
scripts/fo_picoboot.py --port 3240 load FIRMWARE.uf2 --reboot
                                     # an update, as picotool makes one: after the
                                     # CLI's `power boot` (or --bootsel), a computer
                                     # plugged in (Ctrl+Shift+U)
./flipperoneemu log [-n NAME]        # the firmware's log, from its RTT buffer
scripts/fo_rpc.py [-n NAME] [--frames N] [--press KEY ...]  # the firmware's RPC, as a
                                     # computer's app speaks it: its screen streamed
                                     # to PNGs, its keys pressed (--usb: over USB)
./flipperoneemu cli [-n NAME] [CMD]  # the firmware's CLI (UART1); Ctrl-] leaves
./flipperoneemu cli --usb ...         # ... on its USB serial port (a computer plugged in)
./flipperoneemu where [-n NAME]      # where each core is: its PC and function
./flipperoneemu gdb [-n NAME]        # gdb on a device run with --gdb PORT: the MCU's
                                     # two cores, its firmware's symbols and the boot
                                     # ROM's; --linux adds the RK3576's clusters as
                                     # inferiors 2 and 3; -- passes gdb more
./flipperoneemu shot FILE.png        # the screen as a picture
./flipperoneemu shot --hdmi FILE.png # ... or what the HDMI port shows (run --hdmi)
./flipperoneemu status | stop [-n NAME]
scripts/smoke_test.py                # a throwaway device, checked: PASS or FAIL
scripts/linux_check.py               # ... with Flipper OS too: boot, screen, keys, sensors,
                                     # USB, reboot, power-off (keeps a booted card in build/)
scripts/fetch_birriasdr.py           # BirriaSDR's release, once: the check's SDR (the
                                     # Wi-Fi chip lent to an app, libbirriasdr's reads)
scripts/linux_check.py --lora        # ... or the LoRa module (scripts/fetch_lora.py's
                                     # firmware): its USB, Meshtastic's serial API, a
                                     # reboot of its own, a text out and the mesh's answer
scripts/linux_check.py --maskrom [--loader FILE]  # ... or a new device's boot ROM in
                                     # its USB download: the maskrom protocol, a loader's
                                     # download-boot (the installer's) or a usbplug's
                                     # Loader mode (the UFS and the card written), the
                                     # MCU's Maskrom
```

A device is a folder, `devices/NAME`: the MCU's flash (made from the newest recovery
`.uf2` the first time, and written to as the firmware writes its flash), its sockets,
QEMU's log, and `mcu.log`: what the firmware writes to its log UART (a PIO program on
GPIO41). By hand: `-M flipper-one,flash=FILE -bios bootrom-combined.bin`;
`bootsel=on` starts with the BOOTSEL button held; `battery=N` sets the battery's charge
(80 % unless told); `-d unimp,guest_errors` logs every access to what is not modelled
yet.

### Your own MCU firmware

`--uf2` takes a recovery `.uf2`: the partition table and the firmware at their
addresses, the firmware without try-before-you-buy. A build's own
`flipperone-mcu-firmware.uf2` will not do: its blocks are partition-relative, for the
boot ROM to place in a partition, and with a release preset it is also a TBYB image,
which a normal boot skips. Build
[flipperone-mcu-firmware](https://github.com/flipperdevices/flipperone-mcu-firmware)
with `FW_RECOVERY` on and give its `recovery.uf2`. The ELF beside it gives `log`,
`where` and `gdb` their symbols, and the build's `FW_TARGET` (its `CMakeCache.txt`)
picks the board, and with it Linux's device tree; `--board f1|f2` says it for a
`recovery.uf2` moved out of its build directory. From a checkout of the firmware next
to this one:

```sh
cd flipperone-mcu-firmware && source scripts/toolchain/fbtenv.sh
cmake --preset f2-recovery && cmake --build --preset f2-recovery
cmake -S . -B build/f1-recovery -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DFW_TARGET=f1 -DFW_RECOVERY=ON  # f1 has no recovery preset
cmake --build build/f1-recovery
cd ../FlipperOneEmu
./flipperoneemu run -n mine --uf2 ../flipperone-mcu-firmware/build/f2-recovery/recovery.uf2 --linux
./flipperoneemu run -n mine --uf2 ~/Downloads/recovery.uf2 --board f2  # moved out
```

## Making apps

A Flipper One app is FlipCTL's: one Python file with its manifest in its head
(`.fap.py`, drawn with the `flipctl` package that the catalogue's Python Runtime
carries), or an AppImage (`.fap.AppImage`). FlipCTL lists what is in `~/Apps` and runs
it on the panel. In the emulator it is the same FlipCTL on the same Flipper OS, so an
app tried here talks to the same interfaces as on the device: ModemManager for the 5G
module (`run --modem`), NetworkManager and nl80211 for the Wi-Fi (`run --wifi`),
FlipCTL's claims for borrowing hardware. `examples/modem-status.fap.py` is one, against
the 5G module.

```sh
./flipperoneemu run --linux --net --modem --detach   # --net: the device fetches over passt
./flipperoneemu app install examples/modem-status.fap.py --open   # into ~/Apps/Dev, then
                                     # FlipCTL opens it (the Python Runtime comes along)
./flipperoneemu key run              # the panel's keys (ok, back, up ... esc, edit, run)
./flipperoneemu shot app.png         # its screen
./flipperoneemu app install "Wi-Fi Scanner"   # or an app of FlipCTL's catalogue, as
                                     # its App Manager installs it
./flipperoneemu app install NAME --catalogue dist/channel   # or of another catalogue:
                                     # an apps.toml (a URL, or a folder on this PC)
./flipperoneemu app list
```

A file from this PC goes to the device through passt's gateway (a one-off server on
this PC's loopback); a catalogue app the device downloads itself, checked against the
catalogue's SHA-256. Another catalogue (`--catalogue`) is an `apps.toml` as FlipCTL's
own: a URL ("@gw" for passt's gateway), or one on this PC, whose folder the launcher
serves to the device the same way, an app's relative `url` taken from beside it; the
runtime a script needs comes from there, or else from FlipCTL's catalogue (a channel
of its own apps alone, as POMEGRANATE's is). An app's first start takes a while here (the Python Runtime about
half a minute): if FlipCTL's spinner stays after it has drawn, a key brings it in front.
FlipCTL reads its folders again when an app is opened, so a file changed is listed
anew from its next `open` (`install --open` does both).

An SDR app uses BirriaSDR's library (libbirriasdr; FlipCTL's FPV Receiver bundles
it) on the Wi-Fi chip, which it borrows from FlipCTL (`POST /claim/mt7921` on its
socket: the chip without its drivers, power-cycled, its USB node the app's). The
emulated chip answers the library as the real one does, and hears a fixed scene: noise,
carriers at 2425, 2452.5 and 5500 MHz, the access point's networks on their channels
(`run --wifi`: beacons and traffic), an analog FPV transmitter on F4 (5800 MHz, PAL).
Its samples never come faster than real time, and a reader that holds back (the
library's recovering mode) only slows them. An app whose DSP the emulated CPU cannot
keep up with, as the FPV Receiver's video, works with the SDR's clock slowed:

```sh
./flipperoneemu run --linux --net --wifi --sdr-speed 0.05 --detach
./flipperoneemu app install "FPV Receiver" --open
./flipperoneemu key view             # its scan: F4 found, its picture shown
```

A scene of one's own takes the place of the fixed one's carriers and FPV transmitter
(the access point's networks stay): a text file, a line an emitter, its centre in MHz
and its level at the antenna in dBm. An I/Q recording (a HackRF's, an RTL-SDR's,
GNU Radio's) is replayed at its frequency, over and over:

```sh
cat > scene.txt <<'END'
tone 2430 -50                         # a carrier
wifi 2462 -45                         # an 802.11 transmitter on channel 11
fpv 5740 -50                          # an analog FPV transmitter (F1)
iq 2441 -55 drone.cs16 20e6           # a recording at 20 MSps: cs16, cs8, cu8, cf32
END
./flipperoneemu run --linux --net --sdr-scene scene.txt --detach
```

A LoRa app talks to the LoRa module, whose firmware Flipper has not published, and so
not what Linux will see of it either. The emulated module (`run --lora`) is built of the
module's parts, an RP2350 and an SX1262, and runs Meshtastic's firmware for the Pico 2:
Linux sees a USB serial port, `ttyACM0`, with Meshtastic's serial API on it.
`examples/mesh-chat.fap.py` is an app on it (the channel's texts, a message sent, the
nodes heard, the radio's region), and `scripts/lora_mesh.py` a client of it for Flipper
OS's shell (`info`, `region`, `send`, `listen`). The module hears the air of
`scripts/lora_air.py`, which relays between devices' modules and has a small mesh of its
own: a bot that answers texts (a direct message too: Meshtastic sends those with PKI, and
the bot has keys), and a repeater. Two devices on one air hear each other, and exchange
direct messages as two Meshtastic nodes do. FlipCTL's apps may open `ttyACM0` (its
`dialout` group); a shell needs sudo.

```sh
./flipperoneemu run --linux --net --lora --detach
scripts/lora_air.py                  # the air, in a terminal of its own (-n NAME ...)
./flipperoneemu app install examples/mesh-chat.fap.py --open
./flipperoneemu app open Dev/mesh-chat.fap.py  # ... in front, once it has drawn
./flipperoneemu key edit down down ok  # its Region: EU_868 (a new node has none, and is
                                     # silent until it has one; the module restarts)
./flipperoneemu key run ok           # Send: the bot answers on the channel
```

An app that watches the cellular network itself, as EFF's Rayhunter does for cell-site
simulators, reads the modem's DIAG port (`ttyUSB0`): Qualcomm's diagnostic protocol, its
log packets of the RRC and NAS messages the modem hears and sends, decrypted NAS among
them. On the device it is the RM520N-GL's interface 0. ModemManager leaves the port
alone (its Quectel plugin lists it as ignored), and FlipCTL's apps may open it (its
`dialout` group). The emulated modem answers the protocol as the module's firmware does;
what it logs comes from `scripts/cell_air.py`, which plays the network and the modem's
side of it: an attach, a commute, an IMSI asked for as networks ask, and a cell-site
simulator's tricks (an IMSI catcher, a flood of rejects, a release to 2G or 3G, 2G given
priority in the broadcasts, null ciphering, paging by IMSI); and on 5G standalone (NR's
RRC, 5GMM) a registration, and a 5G catcher's identity request and reject, a release to
LTE, null ciphering, a SUCI that hides nothing; and SMS the phone never shows, over LTE's
NAS and 5G's: a "silent" one (Type 0), commands for the SIM card; and a location server
asking where the modem is (LPP), which answers with its GNSS fix, or asking by SMS
(SUPL INIT). The SMS reach the modem too, which takes them as the module does
(QMI's WMS): the friend's stored and listed by ModemManager (`mmcli -m 0
--messaging-list-sms`), the silent one and the SIM's not; and the modem's own reach
the air (`cell_air.py --listen SECONDS`, `--echo` to have each sent back). An app
that talks to the modem itself has them over AT too (TS 27.005's commands, as the
RM520N's manual has them: `+CMGF`, `+CMGL`, `+CMGS` ...; `scripts/modem_at.py` sends
some from Flipper OS's shell). The messages are kept in the device's
`modem-sms.json`, as the SIM and the module keep theirs. The air moves the modem's
GNSS receiver too (`{"gnss": {"lat", "lon"}}`), so a scenario can take the device on a journey: `far`
hears the home cell's identity 390 km from home, and `clone` a catcher that copies it on
its own radio, for a detector that keeps a map of the cells it hears. `scripts/modem_diag.py` is a
client of the port for Flipper OS's shell: it sets the log masks (Rayhunter's codes
unless told) and keeps what comes as a QMDL file, which Rayhunter's check tool reads as it
would a real modem's (each scenario says what Rayhunter 0.13 makes of it: `--list`).

```sh
./flipperoneemu run --linux --net --modem --detach
scripts/cell_air.py --wait catcher null-cipher  # (-n NAME) once a client logs
# on the device: sudo python3 modem_diag.py capture --seconds 60 --out cap.qmdl
scripts/cell_air.py --qmdl cap.qmdl catcher  # ... or the QMDL alone, no emulator
rayhunter-check -p cap.qmdl          # (cargo build -p rayhunter-check, in EFF's source)
```

## QEMU patches

| Patch | What |
|---|---|
| 0001 | target/arm: an M-profile chip's own coprocessors (the RP2350's GPIO, DCP and RCP) |
| 0002 | armv7m_nvic: MPU_RNR and MPU_RLAR keep what the Cortex-M33 keeps |
| 0003 | armv7m_nvic: model Lockup (FlipperZeroEmu's 0015) |
| 0004 | hw/arm/boot: leave M-profile CPUs alone (the kernel loader, in a machine with both) |
| 0005 | target/arm: let a machine answer the calls QEMU's PSCI takes (power off and reset of one chip) |
| 0006 | target/arm: read the generic timer's counters without the BQL |
| 0007 | hw/sd/sd: move the card's data without a request per block or a check per byte |
| 0008 | hw/ufs: answer DME_RESET and DME_ENABLE (Rockchip's UFS driver sends them) |
| 0009 | hw/ufs: the link's lanes as a property (the RK3576's link has two) |
| 0010 | hw/ufs: let WriteBooster's flush during hibernation be set |
| 0011 | hw/usb/hcd-xhci: a property for an ERSTBA written high then low (as DWC3's) |
| 0012 | hw/dma/pl330: let the machine go on during a long transfer |
| 0013 | target/arm: an exception return without the BQL when the PMU is idle |
| 0014 | hw/sd/sd: a multi-block transfer's bytes a block at a time |
| 0015 | hw/ufs: answer a LUN with no logical unit, and the configuration descriptor (U-Boot's scan) |
| 0016 | hw/char/pl011: a transmit that does not wait for the chardev (a program that stops reading cli.sock stopped the machine) |
| 0017 | hw/ufs: a device provisioned: boot LUs, a writable bBootLunEn kept in the device's own state, enhanced1, the configuration descriptor (the Flipper OS installer's scheme) |
| 0018 | hw/intc/arm_gic: one update for a distributor write (a 32-bit write, as Linux masks an interrupt with, looked at every interrupt for every CPU four times) |
| 0019 | accel/tcg, target/arm: no BQL for an interrupt the CPU cannot take (a masked one took and let go of the BQL at each pass of the vCPU's loop) |
| 0020 | accel/tcg/mttcg: an interrupt without an exit request (each one another thread raised made cpu_exec return, and the vCPU take the BQL) |
| 0021 | accel/tcg/cputlb: reset dirty only in the mmu_idx in use (every vCPU's sixteen, each time a page of RAM got its first TB) |
| 0022 | hw/intc/arm_gic: one pass over the interrupts for every CPU (a GIC update looked at every interrupt once per CPU) |
| 0023 | hw/ufs: a reference clock gating wait time (bRefClkGatingWaitTime read 0, which Linux complained of) |
| 0024 | target/arm: Linux's KPTI flips of TTBR1_EL1 keep the TLB (under U-Boot's KASLR each system call and interrupt from EL0 flushed it twice) |
| 0025 | hw/ufs: the device's version, its link's highest gear and its health as properties (QEMU's was always UFS 4.1 on HS-G4, its health not given) |
| 0026 | hw/usb/hcd-xhci: a DWC3's ports: USB 2 first, each xHCI port a USB port of its own (QEMU puts USB 3 first and pairs them, so a USB 3 hub's two hubs could not both be on a connection) |
| 0027 | target/arm: the generic timer at its frequency exactly (QEMU counts a tick each whole ns: at 24 MHz each 41 ns, 1.6 % fast; NTP stepped Flipper OS's clock back at each poll), and WFIT/WFET/WFE's timer armed in ns, not ticks |
| 0028 | accel/tcg: broadcast TLB flushes without stopping every CPU (each TLBI ...IS was an exclusive section that woke every halted vCPU, the MCU's too: some 290 for each process a shell starts; now the running CPUs flush between two TBs and the others before they next run: a process starts 2.5 to 4 times quicker) |
| 0029 | accel/tcg, target/arm: exceptions and interrupts without the BQL (each system call, abort and interrupt took it, then again to clear EXITTB: in a boot a third of the vCPUs' busy time waited for it; now half the busy time) |
| 0030 | hw/ufs: a written configuration, applied at the device's initialisation (fDeviceInit): its LUs carved anew, their drives sized to their allocation units, LUs disabled; the configuration kept in the device's own state; a capacity of its own, and a device as its maker ships it (the installer's Reprovision UFS) |

## Layout

| Path | What |
|---|---|
| `qemu/hw/arm/flipper_one/` | The machine and its devices, linked into QEMU's source tree |
| `qemu/patches/` | Changes to QEMU itself |
| `flipperoneemu` | The launcher: run, the window, stop, status, log, cli, console, shot, where, app, key |
| `scripts/` | Setting up QEMU, fetching the firmware, the window (`fo_gui.py`, `fo_view.py`, `fo_link.py`), the launcher's parts (`fo_app.py`: its `app` command's side in the device), the LoRa module's air and a client of it (`lora_air.py`, `lora_mesh.py`), the modem's cell's air and a DIAG client (`cell_air.py`, `modem_diag.py`), checks |
| `examples/` | Apps for the Flipper One against its modules, to install with `app install` |
| `docs/BRINGUP_LOG.md` | What was found on the way, in order |
| `docs/FIRMWARE_BUGS.md` | Bugs in the MCU firmware and Flipper OS that the emulator turned up |

## License

BSD-3-Clause ([LICENSE](LICENSE)). The firmware the emulator runs is not part of this
repository: the MCU firmware (MIT, some files GPL-3.0) and Flipper OS come from Flipper
Devices' builds, the RP2350 boot ROM from Raspberry Pi's releases.
