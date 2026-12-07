# Your own MCU firmware

`run --uf2 FILE` makes a device's flash from a recovery `.uf2`: the partition table and
the firmware at their addresses, the firmware without try-before-you-buy. A build's own
`flipperone-mcu-firmware.uf2` will not do: its blocks are partition-relative, for the boot
ROM to place in a partition, and with a release preset it is also a try-before-you-buy
image, which a normal boot skips.

Build [flipperone-mcu-firmware](https://github.com/flipperdevices/flipperone-mcu-firmware)
with `FW_RECOVERY` on and give its `recovery.uf2`. The ELF beside it gives `log`, `where`
and `gdb` their symbols, and the build's `FW_TARGET` (its `CMakeCache.txt`) picks the
board, and with it Linux's device tree. `--board f1|f2` says the board for a
`recovery.uf2` moved out of its build directory. From a checkout of the firmware next to
this one:

```sh
cd flipperone-mcu-firmware && source scripts/toolchain/fbtenv.sh
cmake --preset f2-recovery && cmake --build --preset f2-recovery
cmake --preset f1-recovery && cmake --build --preset f1-recovery
cd ../FlipperOneEmu
./flipperoneemu run -n mine --uf2 ../flipperone-mcu-firmware/build/f2-recovery/recovery.uf2 --linux
./flipperoneemu run -n mine --uf2 ~/Downloads/recovery.uf2 --board f2  # moved out
```

A pull request's build from Flipper's CI works too: its `mcu-f2-recovery` (or
`mcu-f1-recovery`) artifact holds the recovery `.uf2`.

```sh
gh run download RUN -R flipperdevices/flipperone-mcu-firmware -n mcu-f2-recovery -D pr
./flipperoneemu run -n pr --uf2 pr/flipper-one-mcu-f2-recovery-*.uf2
```

`scripts/smoke_test.py --uf2 FILE [--board f1|f2]` checks a build: [TESTING.md](TESTING.md).
