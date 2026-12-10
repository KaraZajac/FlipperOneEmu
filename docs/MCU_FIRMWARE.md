# Your own MCU firmware

`run --uf2 FILE` makes a device's flash from a recovery `.uf2`: the partition table and
the firmware at their addresses, the firmware without try-before-you-buy. A build's own
`flipperone-mcu-firmware.uf2` will not do: its blocks are partition-relative, for the boot
ROM to place in a partition, and with a release preset it is also a try-before-you-buy
image, which a normal boot skips.

Build [flipperone-mcu-firmware](https://github.com/flipperdevices/flipperone-mcu-firmware)
and give the `recovery.uf2` its build makes beside the firmware (since 8 December 2026,
every build makes one; before, only one with `-DFW_RECOVERY=ON`). The ELF beside it gives
`log`, `where` and `gdb` their symbols, and the build's `FW_TARGET` (its `CMakeCache.txt`)
picks the board, and with it Linux's device tree. `--board f1|f2` says the board for a
`recovery.uf2` moved out of its build directory. From a checkout of the firmware next to
this one:

```sh
cd flipperone-mcu-firmware && source scripts/toolchain/fbtenv.sh
cmake --workflow --preset f2-release   # or f2-debug; f1-release and f1-debug for f1
cd ../FlipperOneEmu
./flipperoneemu run -n mine --uf2 ../flipperone-mcu-firmware/build/f2-release/recovery.uf2 --linux
./flipperoneemu run -n mine --uf2 ~/Downloads/recovery.uf2 --board f2  # moved out
```

A pull request's build from Flipper's CI works too: its `mcu-f2-firmware` (or
`mcu-f1-firmware`) artifact holds the recovery `.uf2` beside the firmware (before 8 December
2026, an artifact of its own, `mcu-f2-recovery`).

```sh
gh run download RUN -R flipperdevices/flipperone-mcu-firmware -n mcu-f2-firmware -D pr
./flipperoneemu run -n pr --uf2 pr/flipper-one-mcu-f2-recovery-*.uf2
```

`scripts/smoke_test.py --uf2 FILE [--board f1|f2]` checks a build: [TESTING.md](TESTING.md).

## Slots and versions

The flash holds two firmware slots, A and B. The boot ROM boots the valid image with the
higher version item, A on a tie; the emulator runs the RP2350's own boot ROM, so it
chooses as a Flipper One does. An update from Flipper OS goes to slot B. Since 9 December
2026 (the firmware's #343) a build without a release tag is version 0.0.0, below every
release; the builds before it were 0.1.0. A recovery `.uf2` writes slot A and, since
#342, erases slot B's header, so A boots whatever B held. Without that erase, a slot B
holding an older build of a higher version kept booting after the recovery.
