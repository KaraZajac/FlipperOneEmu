# Developing FlipperOneEmu

## Layout

| Path | What |
|---|---|
| `flipperoneemu` | The launcher: run, the window, stop, status, log, cli, console, shot, where, gdb, app, key |
| `qemu/hw/arm/flipper_one/` | The machine and its devices, linked into QEMU's source tree |
| `qemu/patches/` | Changes to QEMU itself (below) |
| `scripts/` | Setting up QEMU, fetching the firmware, the window (`fo_gui.py`, `fo_body.py`, `fo_view.py`, `fo_link.py`), the launcher's parts, the airs of the radios and their clients, the checks |
| `examples/` | Apps for the Flipper One against its modules, to install with `app install` |
| `docs/` | These pages, and the ones below |

`scripts/setup_qemu.sh --build` rebuilds QEMU after a change to the machine; never while a
device runs. To try a change while one does, build in a copy of the build folder
(`cp -a build/qemu build/qemu-next`, `ninja -C build/qemu-next qemu-system-aarch64`) and
start devices with `FLIPPERONEEMU_QEMU` set to that `qemu-system-aarch64`. Run the checks
afterwards: [TESTING.md](TESTING.md).

## How it was built

- [RESEARCH.md](RESEARCH.md): the survey this started from: the device, what Flipper
  Devices publishes, and what emulating it takes.
- [PLAN.md](PLAN.md): the order of work.
- [BRINGUP_LOG.md](BRINGUP_LOG.md): what was found on the way, entry by entry.
- [FIRMWARE_BUGS.md](FIRMWARE_BUGS.md): bugs in the MCU firmware and Flipper OS that the
  emulator turned up.
- [PANEL_LINK.md](PANEL_LINK.md) and [HOST_LINK.md](HOST_LINK.md): the device's links, for
  programs of your own.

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
| 0031 | hw/sd/sd: UHS-I: the switch to 1.8 V (CMD11) and the SDR50, SDR104 and DDR50 modes; QEMU's 4-bit tuning block corrected |
| 0032 | accel/tcg/cputlb: an MMIO region that needs no BQL (memory_region_enable_lockless_io) accessed without it, and once, not twice when it is not its TB's last instruction: the RP2350's SIO, whose CPUID FreeRTOS's SMP port reads 125,000 times a second on the LoRa module |
| 0033 | hw/dma/pl330: a burst's beats at once, where each took a round through the queues (a frame to the display 9 ms of the host's, not 40); a channel's turn ends between bursts, since one cut inside a burst left its bytes in the way of the next channel, which the deadlock check then stopped |
| 0034 | util/main-loop: after long work the main loop gives way to who waits for the BQL, for as long as it had it, 0.5 ms at most: with work left to do it took it back before a waiting CPU was awake, and each frame to the display kept every CPU from its devices for 40 to 70 ms |
| 0035 | accel/tcg/cputlb: a page's dirty state looked at with the TLB's lock held: looked at before it, a page could get its first TB in between, and what was written to it later left its TBs as they were (a program ran as what its memory page had held before) |

## Contributing

Pull requests are welcome. Run the checks that cover your change before sending one,
and say in the PR what you ran.
