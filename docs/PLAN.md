# Plan

Goal: the Flipper One's real firmware without the device. The RP2350 runs the MCU
firmware with its own boot ROM, the RK3576 runs Flipper OS, both in one QEMU machine,
with FlipperZeroEmu's debugger-first workflow. Why one machine with both chips:
RESEARCH.md §8.

## M1: the MCU boots ◐
The RP2350B and the published MCU firmware (target `f1`, `dev` builds) to its self-check
screen and its CLI.
- ☑ QEMU 11.1.3 built for aarch64 (`qemu-system-aarch64` has the M-profile CPUs too),
      with the overlay `qemu/hw/arm/flipper_one` (2026-11-23)
- ◐ The RP2350's memory map: boot ROM (Raspberry Pi's release A4), 520 KiB of SRAM,
      16 MiB of XIP flash, the USB controller's RAM, every peripheral block (what is not
      modelled logs), and the atomic aliases (+0x1000 XOR, +0x2000 set, +0x3000 clear)
- ☑ Both Cortex-M33s (Secure, FPU, DSP, 8 MPU and 8 SAU regions) with the RP2350's
      IDAU; PSM powers core 1, which waits in its ROM (2026-11-23)
- ☑ The coprocessors: GPIO (CP0), double-precision (CP4 and CP5, the DCP, 2026-11-24),
      redundancy (CP7, the boot ROM's). QEMU patch 0001 lets a machine have them
- ☑ Boot: the boot ROM verifies the partition table and starts the firmware from
      partition A (QMI direct mode, the flash, ATRANS, SHA-256); try-before-you-buy:
      the flash-update boot of partition B and the image's buy, as an update from
      Flipper OS makes them (2026-11-25); the OTP as the chip leaves the factory,
      the device's own: its IDs (CHIPID: the MCU's hardware UID, BOOTSEL's USB
      serial), random per device, its GPIOs, their CRC (2026-11-28, log 128); its
      programming through SBPI, as the boot ROM's otp_access does it: the firmware's
      `otp whitelabel`, BOOTSEL's USB as the white label has it (2026-11-28, log 129);
      the newer firmware's blocks (`otp program OTP1`: the board, the white label
      with it), the pages it locks locked again at each reset, from their lock
      rows (2026-11-28, log 131)
- ☑ The firmware's settings (its key-value store in the flash's NVM partition):
      written through the boot ROM's program and erase, kept across restarts
      (2026-11-24)
- ☑ Clocks, resets, PSM, XOSC, PLLs, ROSC, TRNG, SHA-256, POWMAN, watchdog, SIO
      (GPIO, FIFOs, spinlocks, doorbells), BOOTRAM's locks, TIMER0/1, the ADC, DWT's
      cycle counter answer; PADS keeps what is written; TICKS: its generators, stopped
      from a reset, and TIMER0/1 and the watchdog counting only while theirs runs
      (2026-11-28, log 125)
- ◐ PIO (three blocks, the RP2350's instructions; the firmware's log UART decoded
      from GPIO41 to devices/NAME/mcu.log, 2026-11-23); the pins and IO_BANK0's
      interrupts; DMA (16 channels) and HSTX (2026-11-23); PWM's duty (2026-11-23)
- ☑ The JD9853 panel and its tearing signal: the firmware's self-check screen in the
      window and to PNG (2026-11-23)
- ☑ The PL011 UARTs: the CLI on UART1 answers (`./flipperoneemu cli`, 2026-11-23)
- ☑ DesignWare I2C: the master (I2C0, the control bus) and the slave (I2C1, the CPU's
      link at 0x69) (2026-11-24)
- ◐ The window, as FlipperZeroEmu's (Kara, 2026-11-23): a Flipper One of this project's
      own drawing around the emulated screen, its 13 buttons and the touchpad to click,
      the keyboard, its 17 LEDs where the device has them; a front-panel link for it and
      any program (docs/PANEL_LINK.md). Drawn and connected, and the screen and its
      backlight are live (2026-11-23); drawn again part by part from measurements of the
      device's renders (scripts/fo_body.py, 2026-11-24); its buttons and touchpad work
      (2026-11-24); its LEDs light as the firmware drives them (2026-11-24)
- ☑ A launcher: run, the window, stop, status, the firmware's log (RTT), its CLI, a
      picture of the screen, where the cores are; a folder per emulated Flipper One;
      gdb on it with the firmware's symbols, the MCU first and the RK3576's clusters
      as more inferiors (2026-11-25, log 83)
- ☑ One's own build of the MCU firmware: its `recovery.uf2` (`-DFW_RECOVERY=ON`), its
      ELF and its board found beside it, what cannot boot refused (2026-12-05, log 171:
      the first contribution from outside, PR #1)

## M2: the MCU's board ◐
- ☑ The control bus (2026-11-24): PCAL6416 (the buttons), IQS7211E (the touchpad),
      DRV2605L (haptics: the window shakes while its motor runs), TPS62868x (the
      display's supply)
- ◐ The main bus (PIO I2C, decoded from GPIO22/23's levels, 2026-11-24): PCAL6416 (rails,
      `MASKROM_EN`; the firmware powers the Linux side and shows "CPU not responding",
      2026-11-24), BQ28Z620 (the gauge: a battery at 80 %, `battery=N`; 3100 mAh,
      the tree's, 2026-11-27), BQ25792 (the charger, no USB input yet; F0B1C2's
      a BQ25798), INA219
      (VSYS), FUSB302 and HD3SS3220 (USB-C and USB-C2, nothing
      plugged in) (2026-11-24): the self-check finds every chip; a charger to plug in
      (the window's Ctrl+U): the charger's flow, the battery charging over time, the
      USB-C chips' partner (2026-11-24); INA4230 ×5, the RK3576's rails and the control
      board's 3.3 V (`power consumption`, 2026-11-24); each rail up while its RK806
      regulator is, and as a real one reads them: its voltages, its currents at rest,
      eight of them negative (their shunts the other way round) (2026-12-04, log 154);
      a USB PD charger in the USB-C port (`usb 3`: usb_pd.c), the FUSB302's PD with it,
      Linux's contract and FlipCTL's charging policy over it (2026-12-10, log 178)
- ☑ The backlight's PWM (2026-11-23); the WS2812 LEDs (17 on three chains, their
      supplies on the control expander, 2026-11-24); the headphone jack: its switch,
      and a headset's mic and buttons on the ADC (2026-11-24)
- ☑ The desktop and menus, the buttons and the touchpad from the window (2026-11-24)
- ☑ RPC: the screen stream and input, through the CLI's `rpc`: the screen streamed
      over the CLI's UART, frame for frame as it shows (scripts/fo_rpc.py, the smoke
      test; the firmware's FW-02) (2026-11-25); keys through it, at once, over the UART
      and over USB (the smoke test presses them); the UART's line no longer waits for
      its reader (QEMU patch 0016); the firmware's FW-03 to FW-06 (2026-11-26, log 84);
      its frames run-length encoded, as the firmware sends them since 2026-11-30, and
      its new home screen and Power Menu in the smoke test (2026-12-04, log 155)
- ☑ USB: the RP2350's controller as a device, and a computer at the cable's end that
      enumerates it: the firmware's CDC port (`37C1:F101`) on `devices/NAME/usb.sock`
      (2026-11-24); BOOTSEL: the boot ROM's own USB boot enumerates (2026-11-24); USB/IP,
      as FlipperZeroEmu's USB is: the device on this PC's own kernel (2026-11-24); an
      update as picotool makes one: `power boot` or the button into the boot ROM's USB
      boot, PICOBOOT (`scripts/fo_picoboot.py`: read, erase, write, a UF2 loaded, a
      reboot through the watchdog) (2026-11-24)
- ☑ The charger's power switch (SDRV_CTRL): `power reboot` (its system power reset),
      ship mode and shutdown (`power ship`, `power off`, the desktop's Power Off: the
      board off until a charger or a computer is plugged in) (2026-11-24); QON (ship
      mode's own wake) waits for where the board has it
- ☑ Checks: `scripts/smoke_test.py` (2026-11-24): a throwaway device through its
      sockets: the boot and each chip, the host link and a frame shown pixel for
      pixel, the LEDs and the motor, the CLI and the firmware's unit tests, the
      buttons and the touchpad, the headset, the Flipper OS menu and its Stop, a
      charger, a computer (the CLI over USB and USB/IP), an update through PICOBOOT
      and a reboot into it, `power reboot` and ship mode, BOOTSEL
- ☑ The newer board, rev. F0B1C2, which the MCU firmware's f2 target (its default
      build) is for: its MCU lines (CPU_INT, the jack, the log UART), its backlight (an
      STI9287CA on GPIO13), its RGB Power LED and the WS2812s' boost, its trackpad
      turned half round, a BQ25798, the INA219's 10 mΩ shunt, the FUSB302's interrupt
      to the RK3576, the Wi-Fi's switched 3.3 V; the main expander's interrupt to the
      RK3576 on both boards; `run --board f2` (2026-12-05, log 163), the default since
      log 168 (`run --board f1` for F0B0C1). Not yet: its SIM card's detect and select

## M3: the RK3576 to a shell ◐
- ☑ The cluster: 4× Cortex-A53 and 4× Cortex-A72, GIC-400, the generic timer at 24 MHz,
      PSCI (QEMU's, over SMC) (2026-11-24); the A72s r1p0, as the RK3576's (2026-12-04,
      log 154); the timer at exactly 24 MHz, where QEMU's
      ran 1.6 % fast (patch 0027, 2026-11-27, log 112)
- ◐ CRU (its registers, the PLLs locked, the clocks the timer counts at), the PMU's
      power domains, the TRNG, the Rockchip timer (the broadcast clockevent), the
      DesignWare UARTs (UART0 the console, UART4 the MCU's line) (2026-11-24); GRFs,
      pinctrl and the GPIO banks as unimplemented registers so far; the GMACs' 125 MHz
      sources at CPLL / 8, the DDR blob's word LPDDR4X (Linux's DFI; LPDDR5 since log
      149), PMU0_GRF's boot
      mode (`reboot` into the MaskROM) (2026-11-26, log 98); the CRU's other reset
      values (a divider at 0 leaves a clock at its PLL's rate: refclko25m_gmac0_out at
      1188 MHz)
- ☑ The published kernel and the Flipper One device tree, started directly: Flipper
      OS's initramfs, to its shell (`scripts/fetch_os.py`, `run --linux`, `console`)
      (2026-11-24)
- ☑ The rk3x I2C (2026-11-24): the MCU's link (i2c0), the RK806 PMIC (i2c1, whose
      regulators most of the SoC waits for; as its power-on sequence leaves them on the
      Flipper One, 2026-12-04, log 154), the main board's chips (i2c2, the MCU's
      main bus: HD3SS3220, INA219, INA4230 ×5, the expander, the charger and gauge),
      the HYM8563 RTC (i2c8); the GPIO banks (v2, interrupts); the main bus's
      two masters take turns, as on a busy bus (2026-11-24); the MCU's link at about
      its real speed: a step the MCU held SCL on goes on when its slave lets go, not
      polled (2026-11-26, log 89)
- ☑ SCMI (TF-A's clocks): the kernel's memory after TF-A's 2 MiB, SMCCC 1.1, the base and
      clock protocols: cpufreq on both clusters (2026-11-24)
- ☑ Temperatures: the TSADC's six channels, warmed by the cores that run, its alarm and
      TSHUT, and the OTP it takes its trims from (the CPU's code and ID too; its first
      bytes as a real RK3576's, log 154); what the
      cores draw follows their clocks and the OPP tables' voltages, so cpufreq's
      cooling cools; the temperature around the device from the panel link and the
      window, the battery's too (2026-11-24)
- ☑ Storage: microSD (dw-mshc, QEMU's SD card) with the published image: Flipper OS
      boots to its login (2026-11-24), the card's data a block at a time (patch
      0014: 48 MB/s, as the UFS) (2026-11-25); the 64 GB UFS, blank (QEMU's UFS host on a PCI
      bus the kernel does not see, patches 0008-0010) (2026-11-24); U-Boot from the image
      (`run --uboot`): U-Boot proper from the card's u-boot.itb, the machine in SPL's,
      TF-A's and the DDR blob's place; its boot menu on the Flipper's screen, the keys,
      a BLS entry booted (patch 0015 for its UFS scan) (2026-11-25); the Flipper OS
      installer (`run --installer`: its Falcon FIT, the machine as SPL), to its
      interface on the screen, the update server's builds and the UFS as its
      target (2026-11-26, log 87); the UFS provisioned as its scheme has it (patch
      0017: boot LUs A and B, bBootLunEn kept), an install, and Flipper OS booted
      from the UFS, the machine as the boot ROM (UFS, then the card) (2026-11-26,
      log 88); the MCU's update within the installer's 180 s: 55 s, the I2C
      link at about its real speed (2026-11-26, log 89); the UFS as the Flipper
      One's: UFS 2.2 on an HS-G3 link, new by its health descriptor (patch 0025,
      2026-11-27, log 108); a UFS as its maker ships it (`run --ufs-factory`: one LU,
      its boot feature off) that the installer provisions, its own "Reprovision UFS":
      the configuration descriptor written, applied at fDeviceInit, its LUs carved anew
      (each LU's drive sized to its allocation units), kept in the device's own state
      (patch 0030, 2026-11-28, log 124); the card a UHS-I one, as a real one's runs:
      switched to 1.8 V (CMD11), SDR104, tuned with the RK3576's own phases, its I/O
      rail at 1.8 V (patch 0031, 2026-12-04, log 156)
- ☑ The models as the campaign sells them (its update of 2026-11-30): 4 GB of LPDDR5
      and a 64 GB UFS, 8 GB, or 16 GB and a 128 GB UFS (`run --memory 8|16`, a device's
      own, `devices/NAME/model.json`); the DDR blob's words LPDDR5 on two 16-bit
      channels, one rank or two, as U-Boot and Linux's DFI read them (2026-11-30, log
      149)
- ◐ The MCU powers it: `VCC5V0_SYS_S5_EN` (the main expander's pin 12) switches it on
      and off, and Linux's PSCI SYSTEM_OFF and SYSTEM_RESET are its own (QEMU patch
      0005) (2026-11-24); `MASKROM_EN` (BOOT0): the RK3576 waits in its MaskROM when
      the rail comes up with it, the MCU's Maskrom does that; the main expander's
      enables pulled down, the machine started as a device in use (2026-11-26, log
      85); the SARADC: the boot strap (BOOT0 grounds it), BOOT1 (the MCU's PWM) and
      the board's revision, which U-Boot reads (2026-11-26, log 86); the boot ROM's
      USB download: 2207:350e, the maskrom protocol, rockusb's download-boot of the
      Flipper OS installer's loader (the machine as SPL in Falcon mode), over
      USB/IP (scripts/fo_rockusb.py) (2026-11-26, log 90); U-Boot's rockusb: Rockusb's
      Loader mode on USB0, the card read and written over USB/IP (2026-11-26, log
      95); a usbplug's Loader mode, the machine's (rkbin's loader: rkdeveloptool's
      `db`, then `wl`): the UFS's LU 0 or the card behind it (2026-11-26, log 97);
      Flipper OS's image flashed onto the card through it, and booted
      (fo_rockusb.py write-bmap) (2026-11-26, log 100); U-Boot over USB (SPL with
      u-boot.itb)

## M4: the link ◐
- ◐ A program in the RK3576's place on the link: the host link (docs/HOST_LINK.md,
      `devices/NAME/host.sock`): the MCU's registers at 0x69 and CPU_INT (2026-11-24);
      the screen's frames over the display SPI, edge by edge to the MCU's PIO
      (2026-11-24), as a wave of edges (2026-11-25)
- ☑ i2c0 (rk3x) with the MCU's register slave at 0x69 and its interrupt line (GPIO2_A6):
      Flipper OS's `flipper-one-mcu` driver and the MCU firmware talk (2026-11-24)
- ☑ spi0 with the MCU's frame sampler: FlipCTL on the emulated screen, the Flipper's
      keys reaching it through the MCU (2026-11-24)
- ☑ The CPU's state, power off, reboot: Linux's states reach the MCU's Host service,
      which cuts the rail after a power-off; its CPU app powers Linux on again
      (2026-11-24); the MCU's firmware updated from Flipper OS over I2C, staged in its
      other slot and booted by the boot ROM's flash-update boot, bought (2026-11-25); the
      UART between the two: UART4 (Flipper OS's ttyS1, OS-05) to the MCU's UART0, which
      its uart_echo answers on; linux4.sock watching (2026-11-27, log 113)

## M5: Flipper OS's hardware ◐
- ☑ Ethernet (GMAC, dwmac 4.20a, RTL8211F): both ports and their PHYs; the first on the
      host's network through passt (`run --net`), SSH from the host (`run --ssh PORT`)
      (2026-11-24); the second on a LAN of its own (`run --lan`: a socket that a VM or
      scripts/lan_host.py joins, the link up while one is there) (2026-11-25)
- ☑ USB: both DWC3 cores (dual-role; QEMU's xHCI for the host role, patch 0011), the
      USBDP PHY, the Type-C port, the charger and battery in Linux; devices plugged in
      from the monitor (2026-11-25); USB0's device role, high speed: a computer on the
      USB-C port (the virtual PC, through USB20_SEL) enumerates Flipper OS's gadget,
      its serial port on usb.sock, all of it over USB/IP (2026-11-25); U-Boot's
      gadget (its rockusb) too, through its own DWC3 driver: XferNotReady on a bulk
      endpoint that asks for it, a transfer ended at its last TRB (2026-11-26, log
      95); the MT7921's Bluetooth (mt7921.c): on USB1 while its rfkill's GPIO
      powers it, its real firmware through MediaTek's WMT, BlueZ's controller
      (2026-11-26, log 99), an LE beacon near it that its scans find
      (2026-11-26, log 104), and a sensor that BlueZ connects to: ACL, L2CAP,
      its GATT services, notifications (2026-11-26, log 107); its Wi-Fi (M5's
      last item); the board's hub, a CoreChips SL6341 (sl6341.c): its USB 2.0
      and SuperSpeed hubs on USB1's two root ports, numbered as a DWC3 has
      them (QEMU patch 0026), the device tree's nodes; the MT7921 behind it at
      SuperSpeed; USB-A and USB-C2 to plug devices into (2026-11-27, log
      109), each with the VBUS the board switches (USB-A's on the main
      expander, USB-C2's once its mux, the HD3SS3220, sees a sink and Linux
      turns it on) (2026-12-05, log 165); a BR/EDR speaker near it that an inquiry finds, which pairs with
      SSP (Just Works) and answers SDP (an A2DP sink) (2026-11-27, log 114),
      and plays: A2DP (AVDTP 1.3, SBC), PipeWire's Bluetooth sink, what it
      plays to a file (`run --speaker`) (2026-11-27, log 115); its remote
      control: AVRCP's target, an amplifier's, its volume PipeWire's to set
      while it plays (absolute volume), logged (2026-11-28, log 127); a shared
      Bluetooth LE air (`run --bt-air`, `scripts/bt_air.py`, 2026-12-05, log 162):
      what the host advertises goes onto it, its scans hear what is on it — a
      scene of advertisers (an iPhone, AirPods, an AirTag, an iBeacon, Eddystone,
      Fast Pair, Swift Pair, a SmartTag, a Tile, a heart-rate strap), another
      Flipper One's advertising, a BLE spam; `bt_sniff.py` tells each kind
- ☑ Audio: the SAIs (0, 2, 6) and the NAU8822: Flipper OS's sound card plays, out of
      QEMU's audio (`run --audio`) (2026-11-25); the internal and the headset's
      microphones, from a WAV file (`run --mic`) (2026-11-25); this PC's own
      sound, live, with no audio driver in QEMU: its wav backend into a FIFO,
      PipeWire's pw-play (`run --audio pc`) (2026-11-28, log 130)
- ◐ PCIe0 and the M.2 slot, HDMI: QEMU's DesignWare host with Rockchip's registers, an
      NVMe in the slot (`run --nvme`) (2026-11-25); HDMI: the VOP2, its IOMMU, the
      transmitter and a monitor (`run --hdmi`, `shot --hdmi`), Flipper OS's console
      on it (2026-11-25), its speakers on SAI6 (2026-12-24, log 186); DP over the
      USB-C port, once the MCU firmware's USB-PD
      negotiates its alternate mode (its PD service is a stub so far) (the RTC: M3; the
      main bus's chips: M2)
- ☑ Speed while FlipCTL draws: the display link's bursts go to the MCU's PIO as a
      wave, paced so that the CPUs get the BQL between them, and Linux's SPI DMA
      no longer runs whole inside its register write (QEMU patch 0012): the sound
      at speed; an exception return takes the BQL only while the PMU counts
      (patch 0013) (2026-11-25); idle measured (158 % of a host core with eight
      vCPUs, the MCU alone 15 %), the GIC's distributor writes one update each
      (patch 0018: 151 %) (2026-11-26, log 91); no BQL for an interrupt the CPU
      cannot take (patch 0019: idle 122 %, linux_check 494 s from 553)
      (2026-11-26, log 92); interrupts without an exit request, the TLB's dirty
      reset in the mmu_idx in use, the GIC's update in one pass (patches
      0020-0022: idle 67-82 %, linux_check 421 s) (2026-11-26, log 93); the
      other CPUs' TLB flushes under the BQL, MMIO's; KPTI (KASLR forces it under
      U-Boot, as on the device): QEMU flushed its whole TLB at each of its flips
      of TTBR1, which keep it now (patch 0024: a system call ten times quicker,
      as quick as without KPTI; the login 15-40 s sooner) (2026-11-26, log 105);
      the cores' power-down idle state, which QEMU's PSCI runs as a WFI, dropped
      from the kernel's tree in a direct boot (QEMU idle at a third of the host
      CPU, an IPI to an idle core four times quicker) (2026-11-26, log 106);
      U-Boot's tree keeps it; the guest's capacity-aware placement (little cores
      as slow as big here) moves tasks between cores for nothing;
      broadcast TLB flushes (a TLBI ...IS at each copy-on-write fault, some 290
      for each process a shell starts) without stopping every CPU: the running
      ones flush between two TBs, the others before they next run (patch 0028:
      a process starts 2.5 to 4 times quicker, linux_check 447 s from 481-520,
      its U-Boot mode 293 s from 403-435) (2026-11-27, log 117); exceptions and
      interrupts taken without the BQL when it guards nothing (patch 0029: a
      boot's busy vCPU time halved) (2026-11-27, log 119); a restart's kernel and
      initrd written back by the boot CPU, its translations flushed first: the
      RK3576 restarts at once, where the main loop was held 10 s (2026-11-28, log
      123); after long work the main loop gives way to a CPU that waits for the BQL,
      and the display's DMA takes a burst at once (patches 0033 and 0034: the worst
      read of an I2C register, on a calm PC, 9 ms and not 37) (2026-12-22, log 183);
      a page's TBs no longer outlive its contents (patch 0035, a race of QEMU's own)
      (2026-12-22, log 184)
- ☑ Wi-Fi (the MT7921 on USB, its Bluetooth there too, log 99): mt7921u on its
      interface 3, its real firmware through the emulated MCU, the interface
      NetworkManager's and FlipCTL's, scans that complete (2026-11-26, log 101); an
      access point near it (`run --wifi`): an open 11g network that a scan finds and
      NetworkManager joins (802.11 frames received and sent, TX status, ROC grants),
      bridged to this PC's network through passt (2026-11-26, log 102); a WPA2-PSK
      network beside it, the 4-way handshake its AP's (2026-11-26, log 103); the
      AP 802.11n: HT with WMM, its data at MCS 15 (144.4 Mbit/s), Block Ack
      sessions accepted (2026-11-27, log 110); a third network, on 5 GHz
      (channel 36, 80 MHz), open, 802.11ax: VHT and HE, its data at HE-MCS 11
      both ways (1200.9 Mbit/s) (2026-11-27, log 116); a WPA3 network beside
      it: SAE (group 19, the PWE by hunting and pecking: sae.c), management
      frames protected (an IGTK; the AP's ADDBA Response protected), AKM 8's
      4-way handshake; a wrong passphrase refused (2026-11-27, log 118); monitor
      mode (the firmware's sniffer): its channel's beacons and the networks'
      clients at their work (data both ways, Block Acks, power save, a laptop
      joining and leaving, probes naming them by WPS and Wi-Fi Direct), each at
      its signal and rate; the RX filter's DROP_OTHER_UC, which FlipCTL's claim
      clears; the channel's survey busy (2026-11-28, log 132); a shared Wi-Fi air
      over a socket (`run --wifi-air`, `scripts/wifi_air.py`), alongside the station
      model and opt-in: frames the chip transmits go onto it, frames on it the chip
      hears on its channel, so emulated Flipper Ones hear each other; the medium also
      hosts a test network and reactive client devices on it (probe with randomised
      MACs, join, carry data, drop and re-handshake when deauthenticated, named by
      their WPS element); the device itself as an access point (hostapd or
      wpa_supplicant AP mode: the firmware's offloaded beacon put on the air on its
      channel, clients joining through the host); and two emulated Flipper Ones on one
      shared air, red against blue (one injects a rogue AP and a deauth flood, the
      other in monitor mode flags both) — for POMEGRANATE (2026-11-30, logs 150–153);
      WPA2 on it for real (2026-12-04, logs 158 and 159): the medium's networks and
      clients WPA2-Personal (the 4-way handshake, CCMP) and WPA2-Enterprise (802.1X:
      PEAP-MSCHAPv2 and EAP-TTLS/PAP through a TLS tunnel, EAP-MSCHAPv2; clients that
      check the server's certificate and clients that do not, an evil twin's capture in
      its self-test), its ciphers its own (`air_crypto.py`, `air_eap.py`, checked
      against their published vectors); the device as a WPA2 access point whose
      clients' data is carried both ways: the AP's frames on the air (the chip's
      802.3 path, which had gone nowhere), ciphered with the keys Linux installs,
      a medium client authorized by Linux's own authenticator; IP on it (2026-12-05,
      log 160): the medium's clients speak IP as their OSes do (`air_ip.py`: DHCP, ARP,
      DNS, TCP, HTTP; Android's, Windows' and Apple's captive-portal checks; a portal's
      sign-in form filled in and submitted, then the check again; DNS lookups in the
      background), the medium's network has the internet behind it or a captive portal
      in front of it (`--beacon-ip`), and a device's own portal (`wifi_portal.py`,
      Linux's sockets, a stand-in for POMEGRANATE's) signs them in over the chip's AP,
      open or WPA2 (the chip ciphering an AP's broadcasts under the GTK, which had gone
      out in the clear; no client asking an AP for WPS enrolment, which had kept an open
      AP's port shut); a monitor reads their DHCP names, lookups, requests and a form's
      fields in the clear on an open network; WPA3 on it (2026-12-05, log 161): SAE
      (`air_sae.py`: P-256, hunting and pecking), AKM 8's handshake, management frames
      protected (a forged deauthentication ignored), transition mode and a WPA2-only
      twin's downgrade (clients with a WPA2 fallback join it, WPA3-only ones and those
      told Transition Disable do not); the medium's client against Linux's SAE (the
      chip a WPA3 AP); a monitor tells each network's security and hears SAE
- ☑ The M.2 slot (Key B: its USB on the hub's port 4) and a 5G modem in it (`run
      --modem`): a Quectel RM520N-GL's QMI interface (rm520n.c), qmi_wwan's, on while
      Linux's tree has the slot's supply up and its power-off and reset lines released;
      CTL, DMS, UIM (a USIM, ready), NAS (registered: LTE with an NR cell, or NR alone
      on the air's word; its signal, its cell, its indications) and WDA, which
      ModemManager registers and FlipCTL's 5G Modem page shows
      (2026-11-27, log 121); its data: WDS's call, raw IP on the bulk endpoints, through
      passt (the modem's addresses passt's, by DHCP), IPv4 (an IPv6 call refused), its
      rates and counters; a call dropped when the modem goes off line (2026-11-27,
      log 122); one card in the slot: `--nvme` or `--modem` (log 122); a reset takes
      the card's power, and Linux's tree gives it back (2026-11-28, log 123); its
      serial ports (AT, NMEA) and GNSS: M6, below (log 134); its SMS: M6, below (log
      169). Not modelled: its voice

## M6: apps against the modules ☐
Goal: a Flipper One app (FlipCTL's: a script, `.fap.py`, or a `.fap.AppImage`) made and
tried in the emulator runs unchanged on the device, against the same interfaces of the
same modules. The modules, as the Kickstarter (2026-11-17 to 12-17, shipping from July
2027), Flipper's docs and the press give them:
- LoRa ($59): a GPIO module, mounted on the back along the body: an RP2350 of its own
  with a Semtech SX1262, 863-928 MHz (868 and 915 MHz band-pass filters, a switchable
  +12 dB LNA, up to +28 dBm), I2C for GPS and sensors; for MeshCore (which Flipper R&D
  showed, relayed by repeaters), Meshtastic and Reticulum. The GPIO header's USB 2.0 is
  the USB 2.0 lanes of the SL6341 hub's port 1, whose USB 3.0 lanes the MT7921 takes
  (Flipper's Wi-Fi/Bluetooth page), so the module is most likely the RP2350 on USB at
  `1-1.1`. Its firmware, and so what Linux sees of it, is not published.
- SDR: today the Wi-Fi chip itself, the MT7921 through BirriaSDR
  (flipperdevices/BirriaSDR: 2190-2610 and 4500-6200 MHz on the Flipper's chip, 14-bit
  I/Q, 10 to 80 MSps, receive only), which FlipCTL lends to apps (its `mt7921` claim;
  the FPV Receiver app).
  The SDR module ($149): a USB device in the USB-A port, screwed to the frame, its
  antenna on SMA; 24-1700 MHz, 10 MHz wide, not final ("undocumented features of some
  unusual chips"), its chip not published.
- 5G ($219): the Quectel RM520N-GL (global) in the M.2 slot under a back plate with four
  SMA ports and a heatsink, the built-in eSIM or a SIM card (M5's model, below).

- ☑ FlipCTL's published apps in the emulator (flipctl-apps' `apps.toml`, its releases):
      installed in `~/Apps` as the App Manager does, run from the panel: the Wi-Fi
      Scanner against monitor mode (its four networks; a watch: traffic, airtime, the
      channel busy, its clients named and typed by their WPS), Ping on the Python
      Runtime (2026-11-28, log 133)
- ☑ A developer's loop: `app install` (a file of this PC's, through passt; or the
      catalogue's, the runtime a script needs along), `app open` (FlipCTL's IPC),
      `app list`, `key`, `shot`; `examples/modem-status.fap.py`, against the 5G module
      through ModemManager (2026-11-28, log 133); another catalogue than FlipCTL's
      (`--catalogue`: a URL, or an apps.toml on this PC served through passt), its
      runtime from there or FlipCTL's, as a channel like POMEGRANATE's needs
      (2026-12-04, log 157)
- ☑ SDR, the MT7921 through BirriaSDR (`mt7921_sdr.c`): the chip's side of its
      protocol, BirriaSDR's Flipper One release (its program known by its SHA-256 at
      the boot ROM's download; the mailbox, GO, STOP, the packet limit; the RF SPI
      bridge, the receive LO's word, the rate, the gain codes, the filter's width; I/Q
      events of 8,320 bytes at 10 to 80 MSps, made as the host takes them, never ahead
      of real time); the ROM's patch kept through a WFSYS reset, as on the chip; the
      descriptor patch of `birria_burst` and the enumeration after it. An RF scene:
      noise, carriers, the Wi-Fi model's networks (OFDM frames: beacons, traffic), an
      analog FPV transmitter on F4 (PAL colour bars). libbirriasdr through ctypes, and
      FlipCTL's FPV Receiver unchanged: its scan finds F4 and it shows the picture, with
      `run --sdr-speed 0.05` (its video thread too slow here for real time)
      (2026-11-28, log 135). Not tried: SoapyBirria; the main branch's older events;
      the program's source faults (8, 9) and their gap markers, which the model never
      has
- ☑ A scene of one's own for the SDR: emitters placed from a file (carriers, Wi-Fi,
      FPV), an I/Q recording replayed at its frequency (cs16, cs8, cu8, cf32);
      `run --sdr-scene FILE` (2026-12-05, log 166)
- ☐ BirriaSDR's newer builds, which FlipCTL's SDR apps bundle since December (the FPV
      Receiver's release-2026-11-30, the Radio Detector's release-2026-12-04; not
      published): they boot MediaTek's own Wi-Fi firmware and drive the radio through
      it, with both chains, the chip's channel filter, IQ and on-chip calibration, and
      2156-2610 and 4500-7200 MHz. The model runs only flipperone.3's program; the
      catalogue's SDR apps start and wait for samples (2026-12-07, log 174)
- ◐ 5G as the RM520N-GL is: SuperSpeed on the hub's port 4 (`2-1.4`), its five
      interfaces (DIAG, NMEA, two AT, QMI on 4: `wwu1u4i4`); Quectel's AT commands,
      as ModemManager and an app use them; GNSS: started by ModemManager's
      gps-unmanaged, its NMEA on `ttyUSB1`, a fix where `--gnss` puts it
      (2026-11-28, log 134); W_DISABLE1#'s airplane mode, as Linux's rfkill drives
      it and Quectel's "airplanecontrol" has it (2026-12-05, log 167); SMS over QMI's
      WMS, as ModemManager has them: the module's memories (the SIM's 50, its own
      255), the routes, a message from the cell's air stored and told (a silent one,
      and the SIM's, not), one sent to the air, all kept in the device's
      `modem-sms.json` (2026-12-05, log 169); SMS over AT as the module's manual has
      them (27.005: text and PDU mode, its character sets, the memories, list, read,
      write, send, delete, +CMTI and +CMT), the same memories (log 170)
- ◐ A detector of cell-site simulators, as EFF's Rayhunter is, with what the Flipper
      has of its modem besides (research: 2026-11-29). Its DIAG (`ttyUSB0`) as the
      module's firmware serves it: Qualcomm's framing, its version, build, log masks,
      its log packets for the codes set; ModemManager leaves the port alone (its
      Quectel plugin lists it as ignored). The cell's air (`scripts/cell_air.py`, the
      device's `cell-air.sock`): LTE's RRC (UPER) and NAS, played as both sides,
      eleven scenarios (an attach, a commute, an IMSI catcher, a flood of rejects,
      redirects to 2G and 3G, SIB priorities, null ciphering, IMSI paging, roaming),
      each with what Rayhunter 0.13 makes of it, which its check tool confirms on a
      capture through the emulated port (`scripts/modem_diag.py`); QMI's and AT's
      cell the air's (2026-11-29, log 137). 5G standalone on the air: NR's RRC
      (0xB821) and 5GMM (0xB80A/B), five scenarios (a 5G catcher's identity request
      and #27 reject, a release to LTE, NEA0, a SUCI with the null scheme); and
      Rayhunter itself ported, in a repository of its own (GPL-3.0): its daemon
      reading this DIAG port, the SIM's home PLMN and the GNSS from ModemManager, a
      service and an app on the panel, detections past Rayhunter's (2026-11-30, log
      138). The air moves the GNSS: a journey, a cloned cell, for the port's cell map
      (2026-11-30, log 139); LTE's serving cell measured (log 140); NR's SIB2 and SIB5
      (log 141); SMS in NAS, LTE's and 5G's: a silent one, commands for the SIM card
      (log 142); a location server's LPP requests, the modem's answers (log 143), its
      SUPL INIT by SMS (log 144); NR's serving cell measured (log 145); releases' own
      priorities, to 2G and from 5G (log 146), a reject's (log 147); QMI's indications
      and AT's answers as the cell moves, on 5G standalone too (log 148); the SMS
      reaching ModemManager, and the modem's own reaching the air (`--listen`,
      `--echo`) (log 169)
- ◐ LoRa (`run --lora`): the module's RP2350 (a second one, its own cluster, flash and
      OTP) on the GPIO header's USB (`1-1.1`, `fo_usb_dev.c`), an SX1262 on its SPI1
      (`sx1262.c`: RadioLib's commands, BUSY, DIO1, time on air), its air a socket
      (`scripts/lora_air.py`: what one module sends the others hear, and a Meshtastic
      mesh of a bot and a repeater). Meshtastic 2.7's firmware for the Pico 2 until
      Flipper's is published (`scripts/fetch_lora.py`); from Flipper OS its serial API
      on `ttyACM0` (`scripts/lora_mesh.py`): a text out on EU_868's LongFast, the bot's
      answer back; a reboot of the module's (its region set) the module's alone
      (2026-11-29, log 136). Direct messages with Meshtastic's PKI (X25519,
      AES-256-CCM), between two emulated Flippers too; `examples/mesh-chat.fap.py`,
      a FlipCTL app on it; `linux_check --lora`. Not yet: MeshCore and Reticulum
      (no published build of theirs for this RP2350 and SX1262), Flipper's own
      firmware, the module's I2C (GPS)
- ☑ A module of one's own (`run --module`, `gpio_module.c`, docs/MODULES.md): a USB hub on
      the header (a USB2514B) with up to four devices, as a file describes it; an RP2350
      with its builder's firmware, whose pins switch the others' supplies; a HackRF Pro
      (`usb_hackrf.c`: libhackrf's protocol, the SDR's scene, 20 MSps), a Proxmark 5
      (`usb_proxmark.c`: its client's frames, a tag at 13.56 MHz and one at 125 kHz), a
      u-blox NEO-M9N (`usb_ublox.c`: NMEA, UBX), an INA3221; the time each takes on USB
      2.0 kept to (`usb_wire.c`); `linux_check --module` (2026-12-22, log 182). Not
      modelled: the Proxmark's own firmware (an AT32F435), its other tags
- ☐ The SDR module, once its chip is published

## Not planned
- The RK3576's mask ROM and DDR training blob (closed), SPL and TF-A's BL31: the machine
  starts at U-Boot proper, in their place, or at the kernel
- The NPU, the GPU (Panfrost falls back to software rendering), the video codecs. So
  FlipCTL's "Testing: flipctl2" row, whose browser (cog, GLES) takes the GPU's DRM
  nodes, stops FlipCTL and leaves the panel dark (2026-11-27)
- Cycle accuracy
