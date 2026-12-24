# What is emulated

The Flipper One is two computers in one case: a Raspberry Pi RP2350 (the MCU), which runs
the screen, buttons, LEDs, battery and power and switches the other on, and a Rockchip
RK3576, which runs Flipper OS (Debian). FlipperOneEmu is one QEMU machine with both chips,
running their firmware unmodified. Both board revisions are there: F0B1C2 (the MCU
firmware's default) and the older F0B0C1 (`run --board f1`).

## The MCU (RP2350)

- **Boot:** the RP2350's own boot ROM verifies the flash's partition table and starts the
  MCU firmware. Each device's OTP is as a chip leaves the factory (its own random ID), and
  the firmware programs it as on the device (`otp program OTP1`).
- **The firmware:** FreeRTOS, its log on a PIO UART, its CLI, its settings kept in the flash
  across restarts.
- **The screen:** the JD9853 panel, driven over HSTX and DMA, and its backlight.
- **Input:** the buttons (through the control bus's I2C expander), the touchpad (IQS7211E)
  and the haptic driver (DRV2605L: the window shakes).
- **LEDs:** all 17, lit in the window as the firmware drives them; in the boot ROM's USB
  boot, F0B1C2's Power LED as the ROM does.
- **Power:** the main bus (I2C from a PIO program) reaches the main board's expander, which
  powers the Linux side, the battery's gauge (BQ28Z620, with the battery info of
  Flipper's packs), its charger (BQ25798, or BQ25792 on F0B0C1), the system rail's
  current meter and the five power monitors on the Linux side's rails. The firmware's
  self-check finds every chip. The charger's ADC reads the input, the system rail, its
  die and the battery's thermistor, whose temperature (the panel's `ambient`) puts the
  battery in the charger's cool, warm, hot or cold range: the charge slows or stops as
  the chip's JEITA settings have it, and Flipper OS reports the range as the charger's
  health. From 40 °C Flipper OS also takes a tenth off the charge current per degree
  (its battery thermal zone, the charger as a cooling device).
- **USB-C:** a charger charges the battery; a computer gets the firmware's USB serial port
  (also as a real USB device on this PC, over USB/IP), and can update the firmware as
  picotool does, through the boot ROM. A USB PD charger (60 W with PPS unless told
  otherwise) talks PD with the port's FUSB302: its messages, GoodCRCs, retries and hard
  resets. The charger chip follows the supply it negotiates, through a cable that drops
  some VBUS.
- **Power states:** `power reboot` power-cycles the board through the charger, and ship
  mode turns it off until a charger is plugged in. The MCU's Maskrom puts the RK3576 in its
  MaskROM.

## The Linux side (RK3576)

- **CPUs:** four Cortex-A53s and four A72s, their clocks from TF-A's SCMI (cpufreq).
- **Flipper OS:** a published build boots from its image on an emulated microSD card, to
  its login: its own kernel and device tree, Debian 13 under systemd, and FlipCTL, which
  draws on the Flipper's screen (its frames go over the display SPI to the MCU firmware)
  and takes its keys (passed on over their I2C link).
- **Memory and storage:** 4 GB of LPDDR5, or the 8 GB and 16 GB models (`run --memory`).
  64 GB of UFS 2.2 (128 GB with 16 GB), blank until something is installed, or as its
  maker ships it (`run --ufs-factory`). The microSD card runs at UHS-I SDR104. An NVMe SSD
  can go in the M.2 slot (`run --nvme`).
- **Sensors:** temperatures (calibrated from the OTP, warming as the cores run), and the
  SARADC: the boot-order strap, the MCU's BOOT1 and the board's revision.
- **Ethernet:** two ports with RTL8211F PHYs; `--net` puts the first on this PC's network,
  `--lan` a cable in the second.
- **USB:** both controllers. The second has the board's hub (a CoreChips SL6341) with the
  Wi-Fi chip on it, and USB devices can be plugged into its USB-A and USB-C2 ports from
  QEMU's monitor. The Type-C port, charger and battery are Linux's too (FlipCTL shows the
  charge, the power flow and both temperatures). A computer plugged into the USB-C port
  enumerates Flipper OS's USB gadget: its network (NCM), MTP and a serial port. A USB PD
  charger gets a contract from Linux's TCPM, and FlipCTL's charging policy then steers a
  PPS supply's voltage, or caps a fixed one through the port's capability sets.
- **Sound:** the NAU8822 codec on SAI2 plays at 48 kHz, to a file or to this PC's sound;
  its microphones (the internal one, a headset's) hear a WAV file.
- **HDMI:** a monitor with speakers, at 1280x720: its picture to a file or a VNC viewer,
  its sound where the codec's goes. On Flipper OS 2531 on, PipeWire has an output for it
  while it is plugged in.
- **Power:** the MCU switches the RK3576 on and off as on the device. Flipper OS's
  power-off and reboot work, and so does the MCU's own Stop.

## Radios

[RADIOS.md](RADIOS.md) has the details.

- **Wi-Fi and Bluetooth:** the MT7921, with its real firmware. NetworkManager joins
  access points near it, BlueZ scans, pairs and plays to a speaker, monitor mode hears the
  clients at their work, and shared airs carry frames between emulated Flipper Ones.
- **SDR:** lent to an app, the Wi-Fi chip is BirriaSDR's receiver (its published
  release), as on the device, and hears a scene of signals.
- **5G:** a Quectel RM520N-GL in the M.2 slot, on a network of its own: data, SMS, GNSS,
  and its Qualcomm DIAG port, which EFF's Rayhunter reads.
- **LoRa:** the module on the GPIO header, running Meshtastic's firmware, on a shared air.
- **A module of your own** on the GPIO header instead: a USB hub with a HackRF Pro, a
  Proxmark 5, a GNSS receiver and an RP2350 with your firmware behind it, at the pace of a
  real USB port ([MODULES.md](MODULES.md)).

## Booting and installing

The device boots through U-Boot from its card, and Flipper OS installs onto it as Flipper's
docs do it: from the MaskROM, the installer's loader over USB, the UFS provisioned and
Flipper OS installed, the MCU's firmware updated over I2C. [BOOTING.md](BOOTING.md) has the
details.

## Not yet

The RK3576's DisplayPort (over the USB-C port) and its GPU, and the newer BirriaSDR builds
that FlipCTL's SDR apps bundle. [PLAN.md](PLAN.md) has the order of work, and
[BRINGUP_LOG.md](BRINGUP_LOG.md) what was found on the way.
