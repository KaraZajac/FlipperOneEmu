# Bring-up log

What was found on the way, in order, with how and what was done. Read these before
modelling anything new: most traps repeat. Numbers go on; an entry is not rewritten.

Tools: `qemu-system-aarch64 -d unimp,guest_errors -D FILE` (every access to a block
that is not modelled yet, every coprocessor instruction the model does not know), the
boot ROM's ELF with symbols (`firmware/bootrom/A4/arm-bootrom.elf`, `objdump -d`) and
its source (raspberrypi/pico-bootrom-rp2350, in `third_party/`), the Pico SDK 2.3.1's
register headers.

## The RP2350 and its boot ROM (2026-11-23)

1. **Coprocessors from the first instructions.** The boot ROM's reset handler reads
   SIO's CPUID, gives itself coprocessor 7 in CPACR and NSACR, and checks every step
   with it: CP7 is the RP2350's redundancy coprocessor (RCP: salted canaries, checked
   booleans, a sequence counter, a panic). The ROM has about 540 such instructions;
   the MCU firmware uses CP0 (GPIO, 45) and CP4 (double-precision arithmetic, 42; its
   PendSV saves CP4's state). QEMU takes every coprocessor instruction but CP10/11 for
   a NOCP UsageFault, and CPACR keeps only CP10/11's bits. QEMU patch 0001: a machine
   gives a CPU a function per coprocessor 0..7 (`arm_m_set_coproc()`); the RCP is
   modelled from the SDK's `hardware/rcp.h` (`rp2350_coproc.c`), CP0 and CP4 log.

2. **TT must say IDAU region 2.** After setting SAU region 7 the ROM runs `tt` on
   0x7fe1 and wants 0x02ce0700: Secure, SAU region 7, IDAU region 2 valid. The
   RP2350 has a fixed IDAU; the ROM's `arm8_bootrom_rt0.S` gives its map of the ROM:
   0x0000-0x42ff Exempt, 0x4300-0x7dff Secure for fetches and Exempt for data,
   0x7e00-0x7fff Secure and NonSecure-callable (the SG entry points). QEMU's IDAU
   interface does not see the access type, so 0x4300-0x7dff is Exempt for both. The
   USB controller's RAM is Exempt too (the ROM's nsboot), and the PPB; the rest is
   NonSecure to the IDAU, for the SAU to decide.

3. **MPU registers read back as the Cortex-M33 keeps them.** The ROM writes MPU_RNR
   with 0x02ce0700 for region 0 and 0xf0-0xf3 for regions 0-3 ("RNR is only 3
   bits"), and MPU_RLAR with bit 4 set, then reads all back. QEMU ignored a region
   number past the last and kept RLAR's bit 4 (RES0 before v8.1M), and gave the M33 16
   regions where the RP2350 has 8 in each security state. QEMU patch 0002; the SoC
   sets 8.

4. **The HardFault handler begins with BKPT.** With no debugger that escalates inside
   HardFault: a Lockup, and QEMU ended with "Lockup: can't escalate 3 to HardFault".
   QEMU patch 0003 is FlipperZeroEmu's 0015: the core stops, the machine runs on.

5. **The aliases.** The ROM pulses three blocks' resets through RESETS' set and clear
   aliases (+0x2000, +0x3000) and checks RESET_DONE with the RCP. Every peripheral's
   registers are a block of 4 KiB followed by its XOR, set and clear aliases, which the
   peripheral applies itself; `rp2_block_init()` gives a model that, and narrow writes
   copied across the word as the APB bridge does. RESET_DONE is ~RESET at once.

6. **Salts from TRNG and SHA-256.** The ROM hashes the TRNG's entropy registers with
   the SHA-256 accelerator for the RCP's salts. The TRNG model always has fresh words
   (QEMU's guest random source, `-seed` repeats them); SHA-256 is computed for real, a
   block at a time as the words come, with the accelerator's byte swap.

7. **The USB controller's RAM is the ROM's working memory.** As an unimplemented
   device it lost what the ROM put there; it is RAM now (4 KiB at 0x50100000).

8. **BOOTSEL is QSPI's CS read low.** The ROM reads the flash's CS line through SIO's
   GPIO_HI_IN: low is the BOOTSEL button, and the ROM went to its USB boot and waited
   for the crystal oscillator. SIO's model reads CS (and the data lines) high, the
   flash's pull-ups; `-M flipper-one,bootsel=on` holds CS low. With XOSC, the PLLs,
   CLOCKS and PSM answering, the ROM takes the flash path: it sets up the QSPI pads and
   QMI, and talks to the flash in QMI's direct mode (next).

9. **QMI's direct mode queues before it is enabled.** The ROM writes a command into
   DIRECT_TX and only then sets EN and ASSERT_CS0N ("Anything queued in TX FIFO will
   start now"); a model that dropped TX while disabled lost the write enable. TX is a
   FIFO that goes out once EN is set, with CS asserted or not; AUTO_CS0N holds CS for
   as long as the host keeps writing (until it next reads the CSR or RX). The flash
   behind it answers byte by byte as a W25Q128JV, its dummy phases counted in clocks
   (8 / lanes a byte), and writes programs and erases back to the image file. XIP is
   CS0's four 4 MiB windows through ATRANS0-3 (BASE, SIZE in 4 KiB sectors): the ROM
   maps the partition it boots at 0x10000000 that way.

10. **SHA-256's SUM registers are not swapped.** The ROM checks the partition table's
    hash (HASH_DEF: its block's first 25 words) and, with a wrong digest, took the
    table for unverified and went to its USB boot. Found with gdb on the ROM's ELF,
    breakpoints on its boot path (`s_varm_crit_ram_trash_perform_flash_scan_and_maybe_run_image`
    and what it calls). The model's SHA-256 was right (against `sha256sum`), but it
    applied CSR.BSWAP to the SUM registers too; the ROM reverses them itself (`rev`
    after reading), as the SDK's `sha256_get_result()` does. BSWAP is for what is
    written. The ROM also writes WDATA a byte at a time (`strb`, the padding) and ends
    with words: bytes are packed into a word in the order they come.

11. **The MCU firmware runs.** The SDK's runtime takes boot lock 7: BOOTRAM's
    BOOTLOCKn are claimed by a read (non-zero if it was free) and let go by a write,
    as SIO's spinlocks; BOOTLOCK_STAT has 1 for unclaimed. TIMER0/1 count the virtual
    clock's microseconds, with alarms and their interrupts; the GPIO coprocessor
    reaches SIO's OUT and OE (the SDK's `hardware/gpio_coproc.h` gives every
    encoding).

12. **Core 1.** `main()` calls `multicore_reset_core1()`: PSM FRCE_OFF.PROC1 set and
    cleared, then a wait for core 1's ROM to push 0 through the SIO FIFO. The SoC has
    two Cortex-M33s now, both started in the ROM; core 1 waits for its salt and a
    launch. QEMU needs core 1's bus as an alias (a region has one container) and the
    machine's CPU count at 2 (TCG makes as many thread contexts); PSM powers core 1
    with `arm_set_cpu_off()` and `arm_set_cpu_on_and_reset()`. A peripheral's
    interrupt goes to both NVICs.

13. **Its log, before its UART works.** The firmware logs to SEGGER RTT too, a ring in
    its RAM: `scripts/rtt.py MONITOR.sock FIRMWARE.elf` finds `_SEGGER_RTT` and reads
    it with the monitor's `xp`. FreeRTOS starts ("Logs initialized", "NVM partition:
    0x00f02000 1004k", the key-value store, "FuriHalOs Init OK"; the DCP's state is
    saved at every switch of thread), then `[CRASH][SerialControlDriver] furi_check
    failed`: `uart_pio_init()` gets no PIO state machine for GPIO41, the log UART,
    since PIO's GPIOBASE reads 0. PIO is next.

## The MCU firmware's start (2026-11-23)

14. **PIO.** The firmware's log UART is a PIO program on GPIO41 (`uart_pio_init()`), and
    the SDK claims a state machine with the pin range it needs: with GPIOBASE (0 or
    16 on the RP2350B, which PIO pins 0-31 start at) reading 0, the claim failed and
    the firmware crashed. `rp2350_pio.c` interprets the PIO's instructions, the
    RP2350's too, each state machine on the virtual clock in picoseconds from its
    clock divider: a block runs its machines up to the present when its timer comes,
    and whenever the CPU touches it or a pin changes; a stalled machine costs nothing
    until then. Forced instructions (SMn_INSTR) run even with the machine disabled:
    the SDK sets a program's start and its pins' directions that way.

15. **The pins.** A pin is driven by the function its GPIOn_CTRL selects (SIO, a PIO
    block), through the overrides and its pad (OD and ISO let go); else by the board,
    else by its pull. Every change goes to the pin's listeners with the virtual time
    of the instruction that made it, and to IO_BANK0's interrupts (INTRn's edges and
    levels, PROCn_INTE/INTF/INTS, IO_IRQ_BANK0 to each core). SIO's GPIO_IN reads the
    pins. A UART decoder on GPIO41 takes the bits from those times: `-M
    flipper-one,log=CHARDEV`; the launcher writes `devices/NAME/mcu.log`. The first
    line through the emulated PIO: "Hardware log output initialized".

16. **Then the ADC.** `./flipperoneemu where` (each core's PC and function, from the
    firmware's and the boot ROM's ELF) finds core 0 in the SDK's `adc_init()`, which
    waits for the ADC's READY.

17. **The ADC.** READY follows EN, and a START_ONCE conversion is done at once: RESULT
    is the board's voltage on that input, from the machine's table (3.3 V on GPIO40-47,
    0.706 V, 27 °C, on the temperature sensor).

18. **Microseconds from the cycle counter.** `furi_delay_us()` counts the DWT's CYCCNT,
    which QEMU's Cortex-M33 does not have. `rp2350_ppb.c` overlays each core's system
    space with the DWT (CYCCNT counts the system clock from the virtual clock while
    DEMCR.TRCENA and CYCCNTENA are set; four comparators, kept), ACTLR, DEMCR and the
    RP2350's EPPB.

19. **The UARTs.** `furi_hal_serial_init()` drains the UART's FIFO and waits for BUSY to
    clear. UART0 and UART1 are QEMU's PL011, which is what the RP2350 has, behind a
    wrapper that gives them the RP2350's XOR, set and clear aliases. UART1 is the CLI's:
    QEMU's first serial port, the launcher's `devices/NAME/cli.sock`, and
    `./flipperoneemu cli [COMMAND]`.

20. **The end of its start.** The firmware's start then runs to its end: the self-check
    starts, and "Startup complete" at 4.4 s. Every chip on its I2C buses is missing
    (nothing is behind the DesignWare I2C, or the main bus's PIO I2C, yet), so each
    service logs that its chip was not found, and the firmware goes on. The CLI answers
    once its service is up: `help`, `device_info` (firmware `dev-23112026-87f6cca3`),
    `uptime`, `free` (203 KiB of 475 KiB free).

21. **The screen.** The JD9853 is wired to HSTX: IO0-3 on GPIO19, 16, 15 and 14, SCK on
    GPIO18, CS on GPIO17, reset on GPIO12, TE on GPIO5. `rp2350_hstx.c` shifts each word
    written to the FIFO out at once, N_SHIFTS cycles of the eight pins' BITn selections.
    `jd9853.c` reads those cycles as QSPI transactions: the instruction (02h, or 32h
    for data on four lines), three address bytes with the command in the middle, then
    the data. RAMWR's bytes fill the panel's 258 × 144 window a byte a pixel, and the
    leftmost 256 of each row are what the glass shows. A frame is a DMA transfer
    (`rp2350_dma.c`: 16 channels, DREQ pacing, the trigger aliases, chaining, IRQs
    DMA_IRQ_0-3) that the firmware starts on TE's rising edge (80 Hz while TEON). QEMU
    first refused the DMA's writes into the HSTX FIFO ("Blocked re-entrant IO"): all
    of the SoC's blocks are one QEMU device, and a transfer started by a write to one
    block reached another. The blocks now let that happen, as the chip's bus does. The
    self-check screen is in the window: "CPU: Dual Cortex-M33 @ 150MHz", "Memory free:
    203K", each chip "NOT FOUND", and its duck.

22. **The backlight.** GPIO6's PWM (`rp2350_pwm.c`: a pin's duty from its slice's TOP,
    CC and polarity) goes to the window. The firmware's default is 10 % (26 of 255),
    for 10 s after the last input (`LED_BACKLIGHT_TIME_DEFAULT`), then off. The window
    draws it by lightness (CIE L\*): at 10 % duty an LED looks about 38 % as bright as at
    full. The buttons come through the control bus's PCAL6416, so after those 10 s the
    screen stays dark until the I2C models are in.

## The buttons (2026-11-24)

23. **The control bus.** The touchpad, the haptics, the display's supply and the
    buttons' expander are on I2C0 (GPIO20/21, 400 kHz), the RP2350's Synopsys
    DW_apb_i2c, which the firmware drives through the Pico SDK's polling calls: a
    command to DATA_CMD (RESTART and STOP flags with each byte), TX_EMPTY waited for,
    TX_ABRT_SOURCE read, STOP_DET waited for. `rp2350_i2c.c` does each command at
    once on a QEMU I2C bus, so TX_EMPTY holds while enabled; an address or byte that
    nothing ACKs aborts as the controller does (TX_ABRT, its source, a STOP, the
    commands after it flushed until CLR_TX_ABRT is read). The SDK disables the
    controller, sets TAR and enables it again between a register's address (written
    without a STOP) and the read after it: the transfer stays open, and the read's
    RESTART is a repeated start. With chips that answer or NACK at once, the
    firmware's start now takes 0.5 s instead of 4.4 s of timeouts.

24. **The buttons.** A PCAL6416A at 0x20 on that bus (`pcal6416.c`): its registers in
    pairs, a port each, the command byte toggling between them; the input port
    through the polarity inversion; an unmasked input that changes pulls INT low and
    sets its interrupt status; a latched input keeps the level it changed to until
    the port is read, which lets INT go. The 13 buttons are on its pins, pressed low,
    in the firmware's `InputKey` order (the panel's key order was chosen to match);
    INT is GPIO46, where the input service waits for a falling edge. The self-check
    now says "Expander control: ok", and the window's buttons reach the firmware: OK
    leaves the self-check for the desktop, the Settings soft key opens its menu, the
    pad moves through it, Back returns, and a key wakes the backlight.

## The touchpad (2026-11-24)

25. **The touchpad.** An Azoteq IQS7211E at 0x56 on the control bus (`iqs7211e.c`),
    its RDY on GPIO9. Its registers are 16-bit words, little-endian, the address going
    up a word every two bytes. The chip senses a cycle at a time and then opens a
    communication window, RDY low until a STOP (or its I2C timeout); in stream mode
    every cycle, in event mode only when the finger came, went or moved. The firmware's
    driver takes one step of its start per window (the product number 0x0458, Show
    Reset, its settings, Ack Reset, a re-ATI, the data, event mode) and from then reads
    the data block, GESTURES to FINGER_2_AREA, in each: a finger seen, it publishes a
    touch's Start, Move and End. The window's touchpad (0 … 1000 across and down) is
    scaled to the chip's X and Y resolution (1000 × 800 as the firmware sets it),
    flipped as its settings ask (the f2 board's are), and a missing finger reads
    0xFFFF. The self-check says "Touchpad: ok"; `input dump` on the CLI shows the
    window's drags; the Touchpad Test app (`desktop start_app touchpad_test`) draws
    them; a touch wakes the backlight. RDY and the expander's INT are open drain with
    the board's pull-ups, which the RP2350's reset does not undo (it forgets what the
    board drives, and the chips' resets come before it).

## The settings (2026-11-24)

26. **The flash's program and erase.** Every setting the firmware saved failed with the
    key-value store's "invalid data detected" (the LEDs' brightness and timeout at its
    start, the haptic driver's calibration), and the NVM partition (0xF02000, 1004 KiB)
    stayed erased. The firmware programs through the Pico SDK's `flash_range_program`,
    which calls the boot ROM's; the ROM queues a page program's command and address as
    two 16-bit QMI entries with the command in the low byte, and the RP2350 sends a
    16-bit entry's low byte first. The model sent the high byte first, so the flash got
    F0h and so on as commands, ignored them, and nothing was programmed or erased.
    Booting only reads, so it never showed. Low byte first, the store works: the settings
    are saved, `nvm list` lists them, and a restart finds them ("Loaded haptic
    calibration data from NVM").

## The haptics (2026-11-24)

27. **The rest of the control bus.** A DRV2605L at 0x5A (`drv2605l.c`), its EN on
    GPIO7: 8-bit registers as the datasheet starts them, the waveform sequencer
    (library effects and waits) from GO, real-time playback, and auto-calibration and
    diagnostics that end with GO cleared and DIAG_RESULT 0. The firmware's haptic
    service calibrates at its first start (GO polled every 10 ms) and saves the result
    (entry 26); the self-check plays a double click when a check fails. The motor runs
    while EN is high, the chip out of standby and playing; how long each library effect
    lasts is not published, so clicks are 60 ms, buzzes 400 ms, the alerts as named.
    The panel link says `haptic 1` and `haptic 0`, and the window shakes its drawing
    meanwhile, as FlipperZeroEmu's does for the Zero's vibration motor. The display's
    VCI supply, a TPS62868x at 0x47 (`tps62868x.c`), takes its voltage and forced PWM.
    The self-check now says "Haptic: ok"; every chip on the control bus answers.

## The main bus (2026-11-24)

28. **I2C from a PIO program.** The main board's chips are on GPIO22 (SDA) and GPIO23
    (SCL), driven by the Pico SDK's `pio_i2c` program: open drain, its pindirs pulling
    the lines low (OE inverted in IO_BANK0), the pad pull-ups letting them up, START and
    STOP made by instructions the CPU pushes for it to EXEC. `i2c_pins.c` reads every
    change of the two pins as the master leaves them (`rp2350_pin_own()`: the chip's own
    drive and the pulls, not what the board drives) and gives it to QEMU's bit-banged I2C
    decoder, which runs the transfers on a QEMU I2C bus; what the chip there puts on SDA
    the board drives on GPIO22. The decoder gives a read bit at SCL's rise; the program
    samples in the middle of the high time, so it reads it. On that bus, the main board's
    PCAL6416 at 0x20: INT on GPIO39, RESET on GPIO38 (the main board's reset, which the
    firmware pulses to cut the Linux side's power), both open drain with the board's
    pull-ups; the control bus's expander got its RESET too (GPIO43). With the expander
    there, the firmware does what the device does after power-on: the expander's outputs
    start high, so the Linux side's rails (VCC5V0_SYS_S5, USB2 select) are on, and the
    firmware takes the host as running, stops the self-check and shows the host's screen.
    No RK3576 answers, so after 5 s it says "CPU not responding". Power opens its
    Flipper OS menu; Stop pulses the main reset, the rails go off, the desktop comes.

29. **The battery's gauge.** A BQ28Z620 at 0x55 on the main bus (`bq28z620.c`): TI's
    standard commands, 16-bit words read from the command's address on, reporting a
    battery (`battery.c`) of assumed numbers: two lithium-ion cells (the firmware's
    charge limit is 8.65 V), 3000 mAh, 25 °C, its charge the machine's `battery`
    property (80 % unless told). It does not run down; its current is what the board
    draws, which follows the Linux side's rail (the main expander's pin 12: the
    PCAL6416 model now says which pins it drives high): 40 mA off, 400 mA on, both
    assumed. The status bar shows "80%". `power show` on the CLI lists the gauge's
    every value; its average power is in 10 mW steps, as the firmware's driver found.
    The CLI's floating-point numbers all come out as their last digit ("0.001V"), the
    gauge's or not: `printf` takes doubles, and the RP2350 does double arithmetic in its
    DCP coprocessor, which is not modelled yet.

30. **The double-precision coprocessor.** Every floating-point number the firmware
    printed came out as its last digit ("0.001V"): `printf` takes doubles, and on the
    RP2350 the Pico SDK does double arithmetic and the float/double conversions in the
    DCP (CP4), which the model only logged. The datasheet (3.6.2) outlines the DCP's
    instructions but not their intermediate formats, and software uses them only in the
    SDK's canned sequences: operands written unpacked, a few steps, the result read back;
    in a multiply, divide or square root the core does the mantissas' arithmetic itself
    and writes it back for the DCP to round, and no sequence branches on what it reads
    in the middle. So `rp2350_dcp.c` keeps the operands as written and works each result
    out at the read that ends its sequence, as IEEE 754 does with the DCP's three
    differences from it (denormals are zero in and out; ties to even; the default NaN),
    including the conversions to and from integers (truncated or rounded, saturated)
    and floats. The engaged flag the SDK checks before using the DCP (is an interrupted
    sequence there to save?) is N of PCMP; saving and restoring carries the operands.
    Two DCPs a core, as the chip has: CP4 the present security state's, CP5 the
    Non-secure one. `power show` now prints 7.960 V and 25.05 °C, and the firmware's
    unit tests pass (`unit_tests`: buffers, NVM, the UI's layout).

31. **The charger and the current meter.** A BQ25792 at 0x6B (`bq2579x.c`): its byte
    map, the 16-bit registers most significant byte first, the settings as the
    datasheet starts them for two cells (the firmware resets them, then sets 8.65 V,
    3 A in and out, the ADC on, ICO), the status, flags (cleared on reading) and ADC
    read-only. No USB input yet: VBUS absent, nothing charging; the ADC reads the
    battery's side, and its TS the NTC through the board's divider as the firmware
    works it back out (25.06 °C). An INA219 at 0x45 on VSYS with a 4 mΩ shunt
    (`ina219.c`): shunt and bus voltages, and the current and power registers from
    CALIBRATION as its datasheet defines them (400 mA, 7.96 V, 3.18 W). The self-check
    now finds every chip but the USB-C pair: "Current meter: ok", "Charger: ok".

32. **The USB-C port, empty.** The FUSB302B (power delivery PHY, 0x22) and HD3SS3220
    (port controller and mux, 0x47) on the main bus (`usb_c.c`), with no cable modelled:
    register files that start as their datasheets have them and keep what is written,
    the FUSB302's SW_RES, read-clear interrupts and non-advancing FIFO address, its
    status reading nothing seen and the FIFOs empty, so the dual-role toggling the
    firmware starts never finds a partner; the HD3SS3220 reporting nothing attached.
    Their interrupts reach the MCU through the main expander and stay quiet. The
    self-check's every line now says "ok", and the start's log has no errors left but
    the blank OTP's.

33. **A DMA that keeps a PIO's FIFO full.** Writing a PIO's TX FIFO ran its state
    machines up to the present first, which is right for the CPU but not for the DMA:
    emulating a state machine's pin changes costs more host time than they take on the
    chip (a WS2812 bit is a few of them), and virtual time follows host time, so each
    word the DMA pushed was shifted out before the next arrived, the FIFO ran dry, and
    the line went quiet for hundreds of microseconds between words. Now a DMA write to a
    TX FIFO only fills it, and the block looks at it next; and when a state machine
    takes a word from a FIFO it feeds (or puts one in a FIFO it drains), the DMA answers
    at once, inside the PIO's run, as its DREQ does on the chip.

## The LEDs (2026-11-24)

34. **The WS2812s.** Seventeen LEDs on three chains (`ws2812.c`), each driven by the
    Pico SDK's ws2812 PIO program at 800 kHz from a DMA transfer: GPIO29 the network
    lights (4), GPIO30 Power, the battery's outline (2) and watts (4), GPIO31 USB
    charging, its watts (4) and the battery's centre, the panel's order. Each chain's
    supply is an output of the control expander (pins 15, 14, 13), which the firmware
    turns on before it writes and off when a chain is dark. A high pulse longer than
    0.56 µs is a 1; each LED takes 24 bits, green, red, blue, and passes the rest on;
    the line low for 50 µs starts the chain again; an LED without power is dark. They
    first decoded as pairs of LEDs with long gaps between: entry 33. Now the CLI's
    `led TYPE COLOR` (numbers: `led 4 1` is Power, green) lights the window's LEDs, at
    the half brightness the firmware sends.

## The link (2026-11-24)

35. **The I2C slave, and a host in the RK3576's place.** The MCU serves the RK3576 on
    I2C1 in slave mode at 0x69 (`i2c_intercom`: 16-bit registers, the address high byte
    first, the values low byte first; CPU_INT on GPIO35). The DesignWare model gained
    its slave side: SAR answered, START_DET and RESTART_DET, the bytes written into the
    RX FIFO with the first of each transfer flagged in DATA_CMD's bit 11 (the firmware
    frames its transfers by it, not by START and STOP, which merge while its interrupts
    are masked), a read served from the bytes the CPU writes to DATA_CMD with RD_REQ
    raised once a byte and SCL held meanwhile, RX_DONE at the master's NACK, STOP_DET.
    Raising RD_REQ again while one was pending made the firmware give a byte too many
    (an "invalid access" in its log), as it would on a chip that did that. The host
    link (`host_link.c`, docs/HOST_LINK.md, `devices/NAME/host.sock`) is the master's
    side for a program, a transfer a line, done a byte at a time as at 1 MHz and
    waiting while SCL is held. Writing CPU state 3 (online) to 0x0040 turns the screen
    from "CPU not responding" to "Waiting for CPU screen…"; the LED colour registers
    light the window's LEDs, the haptic register buzzes, and reading the system
    interrupt register lets CPU_INT go.

## The screen's frames (2026-11-24)

36. **Which 256 columns the glass shows.** The panel's window is 258 pixels a row, and
    the glass shows 256 of them. The model had shown the first 256; it is the 256 from
    the second on. The firmware's history says so: from March its GUI left its first
    column empty ("workaround for the pixel shift bug", a padding of one pixel, on the
    right too from July), and in September (#247) that padding went and the frame
    receiver took it over, putting each frame from the RK3576 one pixel on, so that
    the frame's leftmost 256 columns are the ones that show, as the kernel's binding
    (`flipper,one-display.yaml`) says. The emulated screen moved one pixel left; a
    frame from the link now shows exactly.
37. **The display link.** Flipper OS sends its screen to the MCU over SPI, a whole
    frame at a time (the kernel's `flipper-one-display` driver): "active" (its GPIO0_D1,
    the MCU's GPIO25) low, 258 × 144 bytes of grey (0 black, 255 white) in SPI mode 3
    at 33 MHz on GPIO26 (SCK) and GPIO28 (MOSI), "active" high. The MCU firmware's CPU
    app samples it with a PIO program it assembles at run time (wait for "active", then
    a bit at each rising clock edge, eight to a byte), a DMA channel into one of two
    buffers, and an interrupt on "active" going high that takes the frame if it is
    whole. The host link carries frames now (`frame HH…`, `sent` when it went out;
    `host_spi.c`): each goes out on the pins edge by edge, about 600,000 changes, in
    bursts of 1024 bits that run ahead of the virtual clock. For that the PIO model
    learned two things. `rp2350_pins_drive_at()` changes pins at a given time, which
    may be ahead of the clock, running the state machines up to that moment with the
    levels as they were before making the change, so that a machine samples what it
    would have on the chip, whatever the host's time between bursts. And a machine's
    time never goes back: one that ran ahead with a burst looks again at its own time
    when the CPU comes; a pin's change wakes only the machines that wait on a pin, so
    the LEDs' and the log's machines (PIO2) are not run again at every edge; and the
    machines' timers wait while a burst runs them. A frame takes about 0.09 s of the
    host's time, ten a second, and comes out on the panel pixel for pixel. The MCU
    asks for a frame when it shows the CPU's screen again (bit 1 of the system
    interrupt register, 0x0104); a program answers it as Flipper OS does.

## A charger (2026-11-24)

38. **An expander's latched input, read: INT again.** The firmware latches the main
    board's expander's inputs (and the buttons'), so that a short pulse on one, such as
    the charger's 256 µs INT, is held until it reads the input port; then its worker
    looks at which inputs went from high to low since the last read. The PCAL6416
    model compared a pin's later changes with the pin as it was at the read, not with
    what the read returned: after a pulse had come and gone, the read gave the latched
    low, the pin was high again, and nothing more happened, so the firmware took the
    line for still asserted and every later pulse for no change. On the chip a change
    is from what was read: the pin back high is a change again, INT goes up at the read
    and down again a moment later, and the next read sees the pulse's end. The model
    now does that, the second look at the transfer's end, so that INT's fall is an edge
    for the MCU's GPIO interrupt. A quick press and release between two reads of the
    buttons' expander is now seen whole too.
39. **A charger in the USB-C port.** The panel link's `usb 1` (the window's Ctrl+U)
    plugs in a USB-C charger: 5 V, 3 A offered by its Rp, D+ and D- shorted (a DCP); the
    firmware's PD is not written yet, so it asks for no more. The BQ25792 sees VBUS
    (and VAC1, tied to it) at once, good 30 ms later, a DCP 300 ms after that; its
    status registers follow, each change sets its flag as the datasheet has them (on
    any change, or on the rising edge), and a flag its mask lets through pulses INT,
    through the main board's expander (pin 2) to the MCU. The power flow is the
    charger's: with input, the system runs from it (90 % efficient, assumed) and the
    battery takes what is left, up to the charge cycle's current (precharge, fast
    charge at ICHG, taper as VREG holds it back, done; again on falling VRECHG below);
    with too little input, the input current is the limit (IINDPM). From 5 V at 3 A,
    that is about 1.6 A into the battery with the Linux side off, 1.3 A with it on. The
    battery's charge now follows its current over the virtual clock's time, out or in
    (`battery=` is where it starts), and the gauge reports it: the charge rising, the
    current positive, DSG off. The FUSB302 sees VBUS and the Rp's level on CC1, its
    toggling ends as a sink, its INT_N to the expander's pin 3; the HD3SS3220 attaches
    as a sink. With the Linux side on, the firmware hands the main board's expander to
    the CPU and leaves its interrupts alone; with it off (Stop), it logs each of the
    charger's interrupts as they come: VBUS_PRESENT and AC1_PRESENT, PG, then IINDPM,
    BC1.2_DONE, VBUS and CHG, DPDM_DONE; and `power show` has "USB DCP (3.25A)" and
    "Fast charge (CC mode)".

## USB (2026-11-24)

40. **The MCU's USB, and a computer at the other end.** The RP2350's USB controller as a
    device (`rp2350_usb.c`): its registers (the write-clear ones, BUFF_STATUS,
    SIE_STATUS, EP_ABORT_DONE, take the written mask by whichever atomic alias it comes,
    as TinyUSB clears them through the clear alias) and its 4 KiB DPRAM: the SETUP
    packet, each endpoint's control and buffer control (two halves, the selector
    between them put back to buffer 0 by the SEL bit TinyUSB sets at each arming, taken
    at the endpoint's next transaction since the CPU writes the DPRAM as memory), EP0's
    buffer at 0x100. A computer (`usb_host.c`, the panel link's `usb 2`) plugs in: 5 V
    and 500 mA (the charger sees a standard port), and its data lines, which reach the
    MCU while the main board's USB mux (USB20_SEL, the expander's pin 8, which the
    firmware raises with the Linux side's rail) leaves them on it. When the device pulls
    D+ up, the computer resets the bus and enumerates it as a PC would, a transaction at
    a time on the virtual clock: the firmware's TinyUSB stack answers as
    `37c1:f101 "Flipper FZCO" "Flipper One MCU Debug …"`, and its CDC ACM function goes
    to `devices/NAME/usb.sock`, DTR up while a program is connected there: the CLI's
    session starts, with its banner (`./flipperoneemu cli --usb`).
41. **BOOTSEL: the boot ROM's own USB.** Started with BOOTSEL held (`run --bootsel`) and
    a computer plugged in, the boot ROM died at once (its `varm_dead`, a BKPT in a
    HardFault). Three things, one after another. Before its USB boot, the boot ROM sets
    each of the 64 OTP pages' software locks (OTP_SW_LOCKn) and reads them back under an
    RCP check; the OTP's registers were not modelled and read 0: now the locks keep what
    is written, ORed in. Then it chose UART boot, not USB: it looks at QSPI SD1 with
    BOOTSEL holding CS low, and the model had the data lines pulled up; undriven, as
    they are when the flash has no command, they read low. Then its USB boot, which runs
    NonSecure with SAU regions for RAM only, faulted on the USB controller's registers
    (AUVIOL): on the RP2350 the peripherals are Exempt to the IDAU and ACCESSCTRL says
    who reaches them, which the boot ROM had set for the USB controller; the model's
    IDAU now exempts the APB and AHB peripherals and SIO (ACCESSCTRL's filter is not
    modelled). Then the computer's enumeration got a STALL at a status stage: it had
    sent the next SETUP 44 µs after the last status packet, before the boot ROM's
    interrupt handler had taken that packet, and the SETUP reset the transfer the late
    completion then found missing ("received unexpected packet": halt). On the chip the
    handler takes a packet within a microsecond, long before a host's next; the
    emulated CPU on its own thread can lag the virtual bus, as FlipperZeroEmu's host
    found too. The host now sends nothing while the controller's interrupt is up (10 ms
    at most). The boot ROM enumerates: `2e8a:000f "Raspberry Pi" "RP2350 Boot"`.
42. **USB/IP: the MCU's USB on this PC.** `run --usbip PORT` serves the device over
    Linux's usbip protocol (the server is FlipperZeroEmu's, on this USB's
    transactions); `sudo scripts/usbip_attach.py --port PORT` hands it to the kernel's
    vhci-hcd, and `scripts/fo_usbip.py` speaks it from userspace. The computer at the
    cable's end keeps the bus (the reset, the address); each URB the PC's kernel sends
    becomes control or bulk transactions, and the built-in CDC bridge stands aside
    while the PC has the device. The firmware's CLI answers over it; with `--bootsel`
    it is the boot ROM's drive and PICOBOOT that the PC gets. Seen on the way, in the
    firmware: its USB CLI (cli_vcp.c) only clears its "transmitting" flag when a
    transmission completes, so a reset or a SET_CONFIGURATION while output is still on
    its way (a cable pulled out in the middle of a command's answer, then plugged in
    again) leaves it mute until the MCU restarts. The smoke test reads each answer to
    its prompt before going on.

## The headphone jack (2026-11-24)

43. **A headset.** The jack's switch is GPIO42 (high with a plug in: a pull-up of the
    board's, so that it holds through the MCU's resets) and the mic line GPIO47, the
    ADC's input 7. The firmware's headphones service looks every 100 ms: a plug,
    then, a second later, a mic, when the line is above 1.5 V; then a button, from the
    resistance it works out against a 2.2 kΩ bias. A 1.5 V mic was never a mic: the
    model now biases it at 2.2 V through 2.2 kΩ, with the mic as 6.8 kΩ (assumed):
    1.66 V. And the play button's 0 Ω was never a button: the firmware wants more than
    nothing (on a device the switch and the wires give it a few ohms): 10 Ω. Each
    button now comes as the firmware has them: play A, volume up B, down C, assistant
    D (`headset play|volup|voldown|assist` on the panel link; the window's Device menu).

## An update (2026-11-24)

44. **A firmware update, as picotool makes one.** `scripts/fo_picoboot.py` speaks
    PICOBOOT, the boot ROM's vendor interface, over USB/IP: a 32-byte command on the
    bulk OUT endpoint, its data, an empty packet back when it is done; `load FILE.uf2
    --reboot` erases each sector a UF2 touches, writes its pages and reboots, as
    picotool does. What it took:
    - Reads were refused ("invalid address"): the boot ROM checks a NonSecure
      caller's buffer in USB RAM against ACCESSCTRL (its USBCTRL register's NSP bit),
      which was not modelled. It is now: the registers, their password, CFGRESET.
      Its filter on bus accesses still is not.
    - BUFF_CPU_SHOULD_HANDLE read 0. The boot ROM's USB stack keeps a double-buffered
      endpoint's two buffers in step by it (which of the two a completion was), so a
      completion in the second buffer was taken for the first, and the stack armed an
      empty packet too many after an erase: the next read's data.
    - Then, now and then, a write got no answer. The controller's model updated a
      buffer control word with a read-modify-write of both halves; the boot ROM arms
      one buffer with a 16-bit store, and the emulated CPU runs on its own thread: a
      store between the model's read and write was undone, the buffer never armed,
      the host NAKed for ever. The model writes only the half a transaction took now
      (and takes RESET out of buffer 0's half with a compare-and-swap).
    - REBOOT2 arms the watchdog: its count (LOAD, in the 1 µs ticks the boot ROM and
      the SDK run it at) and TRIGGER now reset the chip, keeping what the chip keeps:
      the watchdog's scratch registers (where the next start's kind waits: BOOTSEL, a
      flash update), REASON, POWMAN's boot registers, and the PSM's registers. The
      boot ROM reads WDSEL after a watchdog reset: one that left the oscillators
      running is unsafe for its USB boot, and it makes one more first. With WDSEL
      forgotten, every reset was one of those: a reboot loop.
    - The cores were not reset at all. QEMU resets devices, not CPUs, unless a board
      asks (armv7m_load_kernel() does it for a board's one core): the chip's reset
      set every register back while the cores ran on where they were. Both start
      again in the boot ROM now.
    - Core 1's power (PSM FRCE_OFF.PROC1): QEMU's power-off and power-on each queue
      work for the core, and an on that comes before the off has run is dropped
      ("CPU 1 is already on"); the off then leaves the core off. The firmware's start
      calls multicore_reset_core1(), an off and an on a few instructions apart, then
      waits for core 1's handshake. One piece of work now does what the PSM asks when
      it runs.
    - `--bootsel` holds the button through the first start only: a reboot boots the
      flash, as a hand let go would have it.
    - In the USB/IP client (fo_usbip.py, from FlipperZeroEmu), the set of submissions
      whose replies carry data was the class's, shared by every client in a process,
      and each client numbers its submissions from 1: a second client read replies as
      if data followed and lost its place in the stream. Each has its own now, and
      fo_picoboot.py takes only the reply to what it sent.
    The firmware's `power boot` (the SDK's reset_usb_boot()) reaches the boot ROM's USB
    boot, and the smoke test makes an update: `power boot`, the flash read back, a
    spare sector erased, written and read back, the device's own UF2 loaded (2188
    pages in about 5 s) and read back, a reboot, and the firmware starting again. Not
    yet: the firmware's `power reboot`, which is the charger's (its system power reset),
    and its ship mode and power off.
45. **Two more of the USB controller's rules.** The smoke test's update failed now and
    then: a WRITE without an answer. Caught with the client waiting for ever and gdb
    on the boot ROM's endpoints (nsboot.elf has their symbols and types): both of the
    PICOBOOT OUT endpoint's buffers FULL, BUFF_STATUS clear, and the boot ROM sure it
    had given the controller a buffer. Its USB stack takes a second packet that comes
    while the first is still being written to the flash as queued, and asks
    BUFF_CPU_SHOULD_HANDLE which buffer each was. The chip keeps a second completion
    behind the first ("clearing the buffer status bit may instantly re set it", the
    datasheet says); the model had one bit for both, so the first was lost whenever
    two came before the CPU had cleared it. That happens when the host stops waiting
    for the controller's interrupt (10 ms), which the emulated CPU, on a busy host,
    sometimes takes. The model queues them now. And an endpoint in EP_ABORT NAKs every
    transaction until it is let go, as on the chip: the boot ROM takes back an armed
    buffer that way at each transfer's start. Eight loads of the firmware in one
    session (17,500 writes) went through, where one had failed before. (Having the
    host wait for the CPU to sleep before each transaction, tried first, only hid
    it.)

## The charger's power switch (2026-11-24)

46. **`power reboot`, ship mode, power off.** The firmware does not reset the MCU for
    `power reboot`: it asks the BQ25792 for a system power reset (SDRV_CTRL = 3 in
    REG 0x11, SDRV_DLY set: at once), which opens the ship FET for 350 ms, so that
    everything on VSYS starts again. Its `power ship`, `power off` and the desktop's
    Power Off are the same register's ship mode and shutdown (after waiting for USB to
    be unplugged: the charger refuses either while there is an input, as the
    datasheet says). The board now has a supply that the charger cuts: the chips as
    reset, the RP2350's cores held off through the reset, the screen, its backlight
    and the LEDs dark, no load on the battery, and `power off` on the panel link (the
    window says so). It comes back after the 350 ms, or when a charger or a computer
    is plugged in (shutdown's only way out). Ship mode also wakes on QON pulled low:
    where the Flipper One has QON is not known yet. A machine reset in QEMU resets
    the CPUs only if the board asks, so the cores could be held off right there.

## The RK3576 (2026-11-24)

47. **Flipper OS's kernel, to a shell.** A build's Flipper One image (build 2501: 6 GiB,
    GPT: `loader`, `metadata`, `root`) keeps its kernels in a btrfs root: a `boot`
    subvolume with the boot entries (BLS), and in each profile (snapshots `@Minimal`,
    `@Desktop`, ...) the kernel, initrd and device trees an entry names.
    `scripts/fetch_os.py` takes them out without a mount (`btrfs restore` reads the
    filesystem from a file) into `firmware/os/BUILD/`. The machine now has the RK3576
    beside the RP2350: four Cortex-A53s (MPIDR 0x0-0x3) and four A72s (0x100-0x103) in
    two clusters, EL2 and no EL3, PSCI from QEMU over SMC (as TF-A's BL31 gives it), the
    GIC-400, the generic timer at 24 MHz, 4 GiB of DRAM at 0x40000000, UART0 and UART4 as
    16550s. `run --linux` starts the kernel with the device tree of the board revision
    the MCU firmware is for; its cores stay off without one. What it took:
    - QEMU's `arm_load_kernel()` walks every CPU of the machine: it would have made the
      RP2350's M33s Linux CPUs and PSCI secondaries. Patch 0004 leaves M-profile CPUs
      alone. And PSCI finds a core by its MPIDR: the M33s had QEMU's default 0 and 1,
      which are A53s 0 and 1 here; they have ids no A-profile core has now.
    - The kernel stopped where the clocks come up: `time_init()` registers the CRU's
      PLLs and polls each one's lock bit with `readl_poll_timeout()`, which needs a
      clock that runs to time out: none does yet there. The CRU is modelled: its
      registers kept (with their write masks in the top half, as Rockchip's are), each
      PLL locked. Its PLLs start in slow mode (the crystal) until the kernel sets them.
    - Then every core sat in PSCI's CPU_SUSPEND: the device tree's idle state says
      `local-timer-stop`, so the kernel wakes idle cores with a broadcast timer, the
      Rockchip timer at 0x2acc0000, which nothing modelled. It is now: a count down at
      the rate the kernel has set clk_timer0 to (CPLL / 10, 100 MHz), worked out from
      the CRU's registers as the kernel works it out.
    - The PMU's power domains (the kernel's own table for the RK3576: on/off, repair and
      chain status, idle requests acknowledged) and the TRNG (32 bytes ready on request)
      are modelled: each timed out, one after another, for minutes.
    The kernel reaches `/init` 14 s after power-on; Debian's initramfs looks for the root
    filesystem, which has nowhere to be yet, and drops to BusyBox:
    `./flipperoneemu console 'uname -a'` answers `Linux (none) 7.4.0-rc4-g08a94c1da821
    ... aarch64`, the device tree's model is "Flipper One rev. F0B0C1", 8 CPUs, 4 GB.
    The MCU firmware runs beside it as before. What fails, and comes next: the rk3x I2C
    (the MCU's link on i2c0 — `flipper-one-mcu 0-0069` times out — the RK806 PMIC on
    i2c1, which most regulators wait for, the main board's chips on i2c2, the RTC);
    SCMI (its shared memory at 0x4010f000 is RAM to the kernel without the reserved
    region U-Boot adds, and nothing answers it); storage; DWC3, PCIe, GMAC, the display.
48. **The RK3576's I2C, its PMIC and clock, and the link to the MCU.** Nine rk3x I2C
    controllers, as Linux's i2c-rk3x drives them: TX mode sends a count from the TX
    buffer, its first byte after a START the address byte; REGISTER_TX sends the
    target and register bytes, restarts and reads; RX reads on. A count is a few steps
    (a START with its address, bytes out, bytes in), each done when the target takes or
    gives it, so that a target that holds SCL is waited for. The driver first looks
    at ST (0x220) for SDA and SCL: it read 0, a bus held low, and tried to recover it
    with GPIOs that read 0 too; ST says idle now, and the GPIO banks are modelled
    (Rockchip's v2: VER_ID, each register in halves with write masks, interrupts by
    level or edge), pulled up unless the board drives a pin. On the buses:
    - I2C1: the RK806 PMIC (a register file: its ID, the regulator enables with their
      nibble of write mask, read back with both bits). Everything that waited for its
      regulators probes: the SD host (no card), the ADC, the HDMI PHY, the UFS host
      (which fails at its own registers: not modelled yet).
    - I2C8: the HYM8563 clock, QEMU's time: "setting system clock to 2026-11-24...".
    - I2C2 is the main board's bus, which the MCU's PIO I2C drives too: two masters on
      one QEMU bus. The kernel finds the HD3SS3220, the INA219, the expander, the
      charger and gauge (whose drivers then fail to register their power supplies);
      the five INA4230s are not modelled.
    - I2C0 reaches the MCU's I2C1, in slave mode at 0x69, through the RP2350 model's
      target functions, which hold SCL until the MCU firmware's interrupt handler has
      taken or given a byte; the MCU's CPU_INT (GPIO35) is the RK3576's GPIO2_A6.
    Flipper OS's `flipper-one-mcu` driver reads the MCU's system interrupt ("MCU
    restarted, restoring its settings") and registers its input devices: Flipper One
    Haptic, Buttons, Touchpad, Headset, Software Buttons. The MCU firmware gets CPU
    state 2 and its screen says "Waiting for CPU screen…". Open: the MCU logs "invalid
    access" (the kernel reads and writes registers this firmware build does not have)
    and the kernel's UCSI part finds no device tree node; in one of six starts with the
    kernel running, the MCU's PIO I2C hung in its first read of the main bus — not
    seen since, to be looked into if it comes back.
49. **The display link: Linux's frames on the MCU's screen.** Flipper OS's
    `flipper_one_display` driver (DRM, on SPI0) sends a frame for each commit: "active"
    low (the RK3576's GPIO0_D1), the frame over SPI, "active" high. SPI0 waited for its
    DMA channels: the three PL330s are QEMU's model now. The kernel's AMBA bus reads a
    PrimeCell's IDs from the last 0x20 bytes of its region, 16 KiB here, where only
    unimplemented space lay behind QEMU's 4 KiB of registers: the IDs are there too
    now. The Rockchip SPI controller is modelled as the driver uses it: words written
    to TXDR go out at once (QEMU's PL330 writes a burst to a fixed address as one
    write, so with TX DMA on each byte of an access is data), an idle controller, the
    newer kind's 64-word FIFO, a word back for each word sent when it is not transmit
    only. The board takes SPI0's bytes between "active" falling and rising (the GPIO
    banks tell it of their pins' levels) and the frame goes to the MCU as host_spi.c
    sends the host link's frames, edge by edge on its GPIO25, 26 and 28. From the
    initramfs's shell: `echo 0 > /sys/class/graphics/fb0/blank` (the commit that
    switches the display on) shows what was in the framebuffer on the MCU's screen,
    and each blank and unblank again; plain writes to /dev/fb0 commit nothing in this
    kernel. FlipCTL, which draws with DRM, needs the root filesystem.
50. **Storage: Flipper OS boots, and FlipCTL is on the screen.** The microSD slot's
    host is a DesignWare MSHC, which QEMU does not have: modelled in front of QEMU's
    SD card as Linux's dw_mmc drives it (commands to the card at once, responses,
    RINTSTS; data through the internal DMA's descriptor chain, or the FIFO for the
    driver's few bytes; DATA_OVER, the automatic CMD12; VERID 0x270a, a 32-bit FIFO).
    QEMU's SD cards are a power of 2 in size: the device's card is the build's image
    made 8 GiB (sparse), `devices/NAME/sd.img`, made by `run --linux` the first time.
    QEMU's card offers no 1.8 V signalling, so the kernel keeps it at 3.3 V high speed
    (no UHS tuning). The first try stopped at the card's first command: CPU 0 took
    interrupts and nothing else, the SD host's among those it never got to. The
    card-detect pin (GPIO0_A7, low with a card in) had BOTHEDGE set by the kernel, which
    makes a pin edge-triggered whatever INT_TYPE says; the GPIO model took it as a
    level, active low, pending for as long as the card was in. With that right: "mmc0:
    new high speed SDHC card", `mmcblk0` with its three partitions, the initramfs
    mounts the btrfs root, and systemd starts ("Welcome to Debian GNU/Linux 13
    (trixie)!"). The boot entries leave out `rw`, and Debian's initramfs mounts the root
    read-only then, where a first boot must write /etc/machine-id: `run --linux` adds
    `rw`. The first boot takes about 8 minutes (ldconfig alone 3.5), then
    `flipperone-8a726c login: user (automatic login)`. `flipctl.service` ("flipctl on the
    Flipper One panel") runs, and its interface is on the Flipper's screen in the
    window (Temperature, Power flow, Profile: Minimal, the hostname, Menu and Desktop);
    the View key opens its menu (Desktop Computer, Apps, Files, Network): the key goes
    through the MCU firmware and the I2C link to the kernel's input device, and the
    new frame back over the display SPI. `flipper-one-online.service` reports the boot
    to the MCU. Only the USB gadget's setup fails (the RK3576's USB is not modelled).
    Open: the SD driver warns "Interrupt latency" now and then (its watchdog found an
    interrupt it had not been sent yet).

## The RK3576's power (2026-11-24)

51. **The MCU switches Linux on and off.** On the device the MCU powers the RK3576:
    VCC5V0_SYS_S5, the 5 V rail for the SoC and its PMIC, is the main expander's pin 12,
    which the firmware's Host service switches on (`furi_bsp_linux_start`) and cuts by
    resetting the expander. Until now the RK3576 started with the machine. Now its
    cores wait, off, until that pin goes high, 270 ms into the MCU's start (its BSP
    init). The kernel then starts as QEMU's direct boot starts it, from its images in
    DRAM as they were loaded: saved at the first start and put back at each later one,
    since a run writes over them. Without the rail its cores are off and its devices
    as at power-on: the GIC, the UARTs, the DMA controllers, the I2C controllers and
    what is on their buses, SPI0, the SD host and its card, the CRU, PMU, GPIO and
    timer. QEMU's PSCI stood for the whole machine: SYSTEM_OFF stopped QEMU and
    SYSTEM_RESET reset the MCU too. QEMU patch 0005 lets the machine answer a PSCI call
    first, and those two are now the RK3576's alone. SYSTEM_OFF switches it off (on the
    device TF-A does, and the rail stays on), and SYSTEM_RESET starts it again. All four
    ways work with Flipper OS:
    - `systemctl poweroff`: the kernel's driver tells the MCU 7, 8, 9 (powered off), the
      RK3576 is off, and 300 ms later the MCU cuts the rail and stops its CPU app;
    - the desktop's CPU app: the rail comes on, the kernel starts again, and Flipper OS
      boots;
    - `systemctl reboot`: 6, 8, 10 (restarting), the RK3576 starts again, and the MCU
      leaves its power alone;
    - closing the CPU app while Linux runs: the rail is cut, and the RK3576 is off at
      once (its cores then use no host CPU).
    The panel link reports it (`rk3576 on`, `rk3576 off`: docs/PANEL_LINK.md), and QEMU's
    log (`devices/NAME/qemu.log`) has each change with its time.

52. **The MCU's clock, and the SD card's speed.** With Linux running, the MCU's clock fell
    behind: in a first boot its log said 204 s when 390 s had passed. The SD driver
    also warned "Interrupt latency": its 10 ms watch on a command expired with the
    interrupt raised but not yet taken. Both came from QEMU's global lock (the BQL).
    The main loop runs every device's timers, the RP2350's SysTick among them, and it
    was waiting for that lock most of the time. The firmware counts its time in
    SysTick ticks, and a tick that comes late is lost.
    QEMU's sync-profile (`sync-profile on`, then `info sync-profile`, in the monitor)
    and gdb samples of the lock's holder (`bql.lock.__data.__owner`) found the holder:
    the SD card. QEMU's card asked for every byte whether the medium was in
    (`blk_is_inserted()`, now a coroutine's work, about 300 ns), and read and wrote its
    image a block at a time, one round trip to the block layer's thread pool for each
    512 bytes. A megabyte took 300 to 580 ms, all of it with the lock held by the core
    that wrote the command register. QEMU patch 0007 keeps the medium's state from its
    last change, reads ahead a megabyte at a time, and writes consecutive blocks in one
    request. A megabyte now takes 12 to 18 ms, and over a minute of booting the MCU's
    clock kept 98 % of time, against 81 % before. The generic timer's counters also took
    the lock on every read, and Linux reads them all the time (the vDSO too). QEMU patch
    0006 reads them without it. Measured with and without it: without it the counters
    are the lock's largest wait (549,000 times in 20 s of booting, 32 s of waiting, against
    about 90,000 lock takings there with it); a loop of 200 `date`s in Linux takes 29 to
    36 s instead of 26.5 to 29; and FlipCTL's first frame comes at 198 s instead of 135
    to 169 s. The contention that remains is QEMU's own: exceptions and interrupts are
    taken under the lock. A GIC that looked only at the enabled interrupts for the best
    one (QEMU's rescans all 480 for each core at every acknowledge and EOI) made no
    difference that the benchmark could measure, and was left out.

## The main board's bus (2026-11-24)

53. **The main bus's two masters, and a state machine that ran off its program.** On the
    device the main board's bus has two masters. One is the MCU's PIO I2C. The other is
    the RK3576's I2C2, through which Linux drives the expander, the charger, the INA219
    and the USB-C chips. QEMU's I2C bus has no arbitration, and its core looks up the
    addressed chip only at a transfer's first START. So a transfer that one master
    started while the other's was under way went to the chip the other had addressed.
    Now the bus takes one transfer at a time, as a busy bus does:
    - the RK3576's controller waits while the MCU's transfer is under way (its START is
      tried again every 20 µs);
    - while the RK3576's transfer is under way, the MCU sees SCL held low, as the
      other's clock pulls it. Its PIO program waits at its next bit (`wait 1 pin, 1`,
      its clock stretching), and a START it made meanwhile reaches the bus afterwards.
    Loaded from both sides (Linux reading the INA219 in a loop while the MCU's CLI ran
    `i2c search main` again and again), Linux made 838 transfers. 139 of them waited for
    the MCU's, and 2 of the MCU's STARTs waited for Linux's. Every reading was right
    (7.944 to 7.948 V), with no error on either side.

    Under that load the MCU's PIO I2C also hung: its searches stopped, QEMU's main loop
    ran at 100 %, and Linux reported RCU stalls. There were two causes.
    - **The PIO model's, mine.** The firmware recovers from a NACK by forcing
      instructions (SMx_INSTR) while its state machine waits at `irq wait`. The model
      kept that wait's state through them, so at the next NACK the `irq wait` passed
      without raising its flag, and the firmware never knew. A forced instruction now
      ends the wait. The datasheet does not say which is right; this is the reading
      under which the recovery, which is the Pico examples' own, works.
    - **The firmware's, FW-01** (docs/FIRMWARE_BUGS.md, found with a trace of the state
      machine's last 64 instructions). The same recovery drains the TX FIFO with forced
      `out null, 32`. With autopull, the datasheet's OSR refills in the same cycle as an
      OUT that empties it, so the last word drained stays in the OSR. The program then
      reads it as a header and executes the next words as instructions, and the STOP's
      header (0x0800) is `jmp 0`, into empty instruction memory. In the emulator this
      shows only when the transfer's later words were queued before the NACK came:
      about one search in ten or twenty.
    The emulator had a share in how bad that was. A state machine looping on `jmp 0`
    ran instruction by instruction at 12.8 MHz in QEMU's main loop, which then had no
    time for anything else, and both chips stalled. A state machine that jumps to
    itself, always, now waits for the CPU or the DMA, as a stall does; on the chip such
    a loop costs nothing either. Now FW-01 costs only the bus: QEMU's main thread uses
    10 % of a core, Linux answers, and there are no RCU stalls. The hang in entry 48 (one
    start in six with the kernel running, in the MCU's first read of the main bus) may
    have been this recovery after a NACK at start-up; it has not come back. The MCU uses
    the five INA4230s, which are not modelled yet, only in `power consumption`. Its
    probes of them are NACKs, and so they can set off FW-01 too.

54. **The five power monitors.** The main bus has five TI INA4230s (0x40, 0x41, 0x43, 0x44,
    0x46), four channels each, on nineteen of the RK3576's rails and on the control
    board's 3.3 V. The MCU firmware reads them in `power consumption`, and Linux's
    `ina4230` driver binds to them (Flipper's own, from its INA3221 driver). Both drive
    the same registers, as the datasheet gives them:
    - the shunt voltage in 2.5 µV steps, or 625 nV in the 20.48 mV range;
    - the bus voltage in 1.6 mV steps;
    - the current, SHUNT × CALIBRATION / 2048;
    - the power, CURRENT × BUS / 20000;
    - the 32-bit energy, read as four bytes;
    - a conversion-ready flag at the end of each cycle, which Linux waits for after a
      reset;
    - RST and ACC_RST in CONFIG2.
    Each driver calibrates its own way and reads the same currents. The shunts are the
    board's (the device tree and the firmware agree). The voltages are the rails'
    nominal ones, while the RK3576 runs; the control board's 3.3 V is on whenever the
    board is. The currents are nominal, not measured: Flipper OS at rest, and on the
    two CPU rails so much more for each core of the cluster that is running when a
    channel is read.
    - Without Linux: the control board's 3.3 V at 60 mA, every other rail at 0.
    - With Flipper OS at rest: the A72s' rail at 60 mA and the A53s' at 40 mA, plus
      one A53 core's 120 mA when the reading comes from a shell on it.
    - With eight busy loops: 1.459 A (1.09 W) and 0.520 A.
    The MCU's probes of these addresses now get an ACK, so `power consumption` no longer
    risks FW-01. The smoke test checks the five chips and the control board's rail.

## A check of the whole device (2026-11-24)

55. **The first boot in two to three minutes, and `scripts/linux_check.py`.** With QEMU
    patches 0006 and 0007, a first boot (Flipper OS setting itself up on a new card)
    reaches its login 107 to 200 s after the start; before them, about five minutes
    (FlipCTL's first frame at 321 s). The MCU's clock keeps time through it: 239.2 s of
    its own against 246.8 s of virtual time (97 %), where it was at half speed. Now and
    then a reboot or power-off waits 90 s (one shutdown in five here): BlueZ's
    `mpris-proxy`, a user service, ignored SIGTERM and was killed at the stop timeout.
    It has no Bluetooth adapter to talk to: the Flipper One's is in its Wi-Fi chip,
    which is on USB, not modelled yet. That is Debian's behaviour and none of the MCU
    firmware's.

    `scripts/linux_check.py` checks the whole device, as `smoke_test.py` checks the MCU,
    on a throwaway device:
    - the RK3576 starting at the MCU's rail, and the panel link's `rk3576 on`;
    - the kernel on the Flipper One's device tree, and the MCU seeing CPU states 2 and 3;
    - the login, FlipCTL's frame on the Flipper's screen, and View reaching FlipCTL;
    - Linux reading VSYS (the INA219) and the five INA4230s over the bus it shares with
      the MCU, and its root on the microSD card;
    - `systemctl reboot` (the RK3576 starting again, a second login);
    - `systemctl poweroff` (PSCI off, then the MCU cutting the rail);
    - the MCU's CPU app switching it on again;
    - no oops, panic or RCU stall, and no MCU crash.
    Twenty checks, which pass. A first boot is long, so the first run keeps its card as
    it is after the checked power-off (`build/linux-check/sd.img`, for that Flipper OS
    build). Later runs start from a reflink of it. Two lessons for driving the console:
    getty and the shell throw away what was typed before they were up, so the check
    waits for a shell that answers; and a terminal escape split across two reads must
    be stripped from the text whole, not per read.

56. **SCMI: the CPU clusters' clocks, from the TF-A that the board stands in for.** Linux
    gets the A53s', the A72s' and the GPU's clocks from TF-A, over SCMI: a message in
    shared memory at 0x4010f000, then SMC 0x82000010. Three things were missing:
    - **The shared memory.** It lies in the first 2 MiB of DRAM, which TF-A keeps. The
      bootloader hands the kernel its memory after them, but QEMU's direct boot gave
      all of it from 0x40000000, so `ioremap` of that page warned and SCMI failed. The
      kernel's memory now starts at 0x40200000.
    - **SMCCC 1.1.** QEMU's PSCI does not know SMCCC_VERSION. Linux therefore took the
      firmware for SMCCC 1.0, and `arm_smccc_1_1_invoke()`, which SCMI's transport
      calls, did nothing: no SMC ever came. The board's PSCI hook (QEMU patch 0005) now
      answers as TF-A does: SMCCC_VERSION is 1.1, PSCI_FEATURES lists it, and
      SMCCC_ARCH_FEATURES has nothing. No ARCH_WORKAROUND is offered, since each would
      be an SMC at every exception entry; Linux reports Spectre-v2 as unmitigated.
    - **The server** (`rk3576_scmi.c`). Base protocol 2.0 lists the clock protocol;
      clock protocol 1.0 has 457 clocks as the device tree numbers them, of which
      SCMI_ARMCLK_L (10), SCMI_ARMCLK_B (11) and SCMI_CLK_GPU (456) are there. Each
      takes any rate from 24 MHz to 2.4 GHz in 1 MHz steps. Its names start with
      `scmi_`, since the CRU's own clocks are `armclk_l` and so on, and Linux would not
      register a second clock of the same name.
    Linux now reports "SCMI Protocol v2.0 'FlipperOneEmu:TF-A'", and cpufreq has both
    clusters (408 MHz to 2.016 and 2.208 GHz).

    That cost something, though. schedutil changed the clusters' rates dozens of times a
    second (27 rate sets a second in a benchmark), each with an SMC and, for its
    voltage, a write to the PMIC over I2C (87 transfers a second on I2C1). Flipper OS
    became a third slower (200 `date`s: 34 to 35 s against 26.5 to 29), for nothing:
    the emulated cores run as fast as the host lets them, whatever their clock. So the
    launcher boots with `cpufreq.default_governor=performance`, and the benchmark is
    back at 24 to 27 s. The clocks are still there to set: a governor can be chosen as
    on the device. The Linux check confirms both clusters' cpufreq (21 checks).

## Temperatures (2026-11-24)

57. **The temperature sensor, and the OTP it is calibrated from.** Linux had no thermal
    zones: its TSADC driver reads each sensor's trim from the OTP before it starts the
    sensor, and the OTP's controller was not modelled. The read timed out ("failed
    reading trim of sensor 0", -ETIMEDOUT) and the probe failed. FlipCTL's home screen
    has a Temperature heading. Now there are both:
    - **The OTP** (0x2a580000). The non-secure controller reads a word at a time (the
      address in AUTO_CTRL, then AUTO_EN; RD_DONE in INT_ST; DOUT0). Linux reads the
      256 bytes from byte 0x700, which hold, as the device tree's cells name them:
      - the CPU's code, 35 76;
      - a 16-byte ID, here "FlipperOneEmu". Flipper's kernel derives the Ethernet
        ports' addresses from it: the first six bytes of the SHA-256 of its hex;
      - the six sensors' trims.
      What nothing reads is 0.
    - **The TSADC** (0x2ae70000, SPI 123: `rk3576_tsadc.c`). Six channels: the SoC, the
      big cores, the little cores, DDR, the NPU and the GPU. In auto mode each channel's
      9-bit code follows its temperature by the kernel's own table (285 at 25 °C, 350 at
      85 °C, straight between). Each sensor reads a code or two off. Its trim says by
      how much: the code it read at 30 °C, against a true sensor's 290. The kernel takes
      that off again, at 923 m°C a code. A channel over its alarm code (COMP_INT) raises
      the interrupt. One over its shutdown code (COMP_SHUT) resets the chip, as its CRU
      does, if the TSHUT goes to the CRU (the board restarts the RK3576 as for PSCI's
      SYSTEM_RESET); the TSHUT pin, the other way, is logged, since the board does not
      wire it.
    - **How warm the chip is.** Nominal, not measured, as the power monitors' currents
      are:
      - 25 °C around it, the battery's temperature too;
      - the chip's own 0.4 W, plus each running core's share of the CPU rails'
        currents: 0.26 W for an A72 and 0.09 W for an A53;
      - 20 °C a watt over the ambient for the whole chip, and 8 °C more a watt of its own
        for a cluster's sensor;
      - a time constant of 10 s, with ten samples a second.
      At rest that settles near 34 °C. Eight busy loops took the SoC's sensor from 39 to
      61 °C and the A72s' from 41 to 69 °C in 35 s. Twenty seconds after they ended, the
      sensors were back at 43 to 46 °C.
    Linux now has six thermal zones, which hwmon shows as well, and cpufreq cooling for
    both clusters. FlipCTL's home screen shows the temperature under its heading: 60.1 °C
    just after a boot, which keeps the cores busy. The OTP's bytes read back through the
    nvmem device as written. The device tree names thermal zone 3 the GPU's and zone 5
    DDR's. Its sensor nodes, though, give channel 3 DDR's trim and channel 5 the GPU's,
    and the driver's comment agrees with the trims. Here the two channels read alike.
    The Linux check reads all six zones (22 checks).

58. **The temperature around it, and cores that draw less when slowed.** The panel link
    has `ambient` (and the window's Device menu a few values): the temperature around
    the device, 25 °C until set. The battery takes it at once, for its gauge and the
    charger's TS input. The charger's die is 5 °C above it, where it was a fixed 30 °C.
    The RK3576 warms from it. Raising it found four things:
    - **Slower cores drew the same.** At 85 °C, cpufreq's cooling took both clusters to
      408 MHz, and the chip went on to 116 °C anyway. Linux began its critical
      shutdown, and TSHUT reset the chip at 119.2 °C, again after each boot. Now a
      running core's draw follows its cluster's clock and the voltage the OPP table
      gives that clock: its current as (f / f_top)(V / V_top), its power as (f /
      f_top)(V / V_top)². The INA4230s' CPU rails read that voltage and that current
      too: the A72s' rail at 0.925 V and 1.459 A with four cores running at 2208 MHz.
      At 85 °C the chip now holds near 94 °C, its clusters at 408 to 600 MHz, after
      three alarms.
    - **The A72s never left 816 MHz** (a bug in entry 56's SCMI server). Their rail read
      0.70 V while Linux reported 2208 MHz. A trace of the SCMI messages (a log line in
      the server, for one boot) showed Linux sending that rate. QEMU's `ldl_le_p()`
      returns a signed int, so 2208 MHz (0x839b6800) became a 64-bit number over the
      server's maximum, and RATE_SET answered INVALID. Linux's clock framework does not
      look at `set_rate`'s result, so cpufreq recorded the change and the clock stayed
      at TF-A's 816 MHz. The A53s' top, 2016 MHz, is under 2^31 and worked. The server
      now reads a message's words unsigned. The board's other `ldl_*_p()` reads land
      in `uint32_t`s.
    - **An alarm at its own threshold.** The TSADC compared "at or over". The kernel
      sets an alarm for a trip at the trip's code, and reads that code back a little
      under the trip (84.999 °C for 85 °C, after the trim), so it set the same alarm
      again. It would then go off at every sample until the next code. TSHUT fired at
      119.2 °C, under the 120 °C it was set for. Now both compare "over", as the TRM
      words it ("higher than"): TSHUT came at 120.1 to 120.4 °C.
    - **OS-01, in Linux's driver** (docs/FIRMWARE_BUGS.md). Past a zone's last trip,
      `rockchip_thermal_set_trips()` adds the sensor's trim to INT_MAX, which then no
      longer means "no alarm". The alarm stays armed below the temperature, with
      "Failed to set trips: -34" in the log. Upstream Linux has the same lines.
    What the device does in the heat, now:
    - at 105 °C and a busy loop on each core, the zones pass 115 °C, and Linux's
      protective shutdown ends in PSCI's SYSTEM_OFF 30 s later; then the MCU cuts the
      rail;
    - at 110 °C, the chip reaches 120 °C before that shutdown is done, and TSHUT resets
      it. It boots into the same heat and is shut down again 8 s after each start.
    From about 105 °C around it, Flipper OS cannot run. The smoke test checks that the
    ambient reaches the battery and the charger.

## Storage (2026-11-24)

59. **The 64 GB UFS.** The Flipper One's own storage is 64 GB of UFS 2.2; it boots from
    microSD first, then UFS. Its host (`rockchip,rk3576-ufshc`, 0x2a2d0000) was
    unimplemented registers, which read 0. Linux sized its command descriptors from the
    capability register, the allocation failed with a WARN at every boot, and the probe
    failed (-ENOMEM). Now there is a UFS, in three parts:
    - **QEMU's UFS host** (UFSHCI 4.0, with a UFS device and its logical units behind
      it). It is a PCI device, so it sits on a PCI host of its own (QEMU's generic one)
      that is mapped nowhere: the kernel never sees a PCI bus. The host's registers are
      aliased at 0x2a2d0000, and its INTA (slot 1, which is the host's line 1) goes to
      SPI 361. It moves data in the system's memory with bus mastering, which a reset
      clears, so it is set again at each start of the RK3576. The M-PHY and the GRFs
      around it take what Rockchip's driver writes, as unimplemented registers do.
    - **Three QEMU patches**, each one a small change to its UFS:
      - 0008, DME_RESET and DME_ENABLE. Rockchip's driver resets and enables UniPro
        before it sets its PHY up, and QEMU answered both FAILURE.
      - 0009, a "lanes" property. The RK3576's link has two lanes, and Linux checks
        PA_CONNECTEDTXDATALANES against them ("Tx lane mismatch [config,reported]
        [2,1]"); QEMU reported one.
      - 0010, fWriteBoosterBufferFlushDuringHibernate settable. Rockchip's driver turns
        WriteBooster on and sets that flag, which QEMU kept read-only: three failed
        queries at every boot.
    - **The disk.** LU 0 is the device's `ufs.img`, which the launcher makes blank and
      sparse, as a UFS that nothing was installed on: 64,000,000,000 bytes, 15,625,000
      blocks of 4 KiB ("64.0 GB/59.6 GiB" to Linux). Its inquiry data are QEMU's ("QEMU
      HARDDISK", and "QEMU UFS" for the well-known LUs), not a UFS vendor's.
    Linux now attaches `sda`, with no WARN and no failed query. 32 MiB written to it
    and read back match. Reading 32 MiB takes 4.6 s, against 6.1 s from the microSD: the
    guest's own work bounds both. The Linux check looks for the 64 GB disk on the UFS
    host.

## Ethernet (2026-11-24)

60. **Both Ethernet ports, and a network for the first.** The RK3576's two GMACs and
    the board's RTL8211F PHYs were unimplemented registers. The stmmac driver got as far
    as its PHY, which read all zeros over MDIO, and phylink refused it ("validation of
    rgmii-id ... failed", "cannot attach to PHY"). A spec of what the driver needs came
    first, read from stmmac and the realtek PHY driver in Flipper's kernel. Then the
    model, `rk_gmac.c` (DWC Ethernet QoS 4.20a):
    - **The MAC.** Version 4.20. Its hardware features are as plain as the driver allows:
      one queue each way, 16 KiB FIFOs and 32-bit DMA, with no checksum offload, TSO,
      PTP, EEE, VLAN filtering, counters, wake-up frames or split header. An MDIO
      transfer and a DMA reset are done as they are asked for.
    - **The DMA**, on GMAC4's 16-byte descriptors. TX goes from the current descriptor
      to the tail pointer, frame by frame, padded to 60 bytes, and gives each descriptor
      back. RX writes each frame with its FCS (the driver strips 4 bytes) into the
      descriptors the driver owns, then raises RI at once; on the chip the RX watchdog
      raises it a little later, since the driver sets no IOC. A frame that finds too few
      descriptors waits for the driver's next tail write (RBU).
    - **The PHY**: an RTL8211F at MDIO address 1. Autonegotiation is instant, and the
      link is 1000 Mbit/s full duplex while there is one. INSR and INER drive its INTB,
      which goes low on GPIO1_C1 (port 1) or GPIO1_C2 (port 2), and phylib runs on that
      interrupt; it does not poll.
    - **The network.** Each port takes the next `-nic`, and has no link without one: no
      cable. The launcher's `run --net` puts port 1 on this PC's network through passt,
      which QEMU starts: NAT, DHCP and DNS, with no root needed. This QEMU has no slirp
      (libslirp-devel is not installed), and passt is what Fedora installs with podman.
    The results:
    - both ports attach "RTL8211F Gigabit Ethernet", and port 1 reports "end0: Link is
      Up - 1Gbps/Full";
    - DHCP gives end0 10.10.10.124/24 (passt gives the guest this PC's own address), the
      gateway answers ping, and DNS resolves;
    - 8 MiB from a server on this PC to the device took 0.98 s (68 Mbit/s), and 0.78 s
      back (86 Mbit/s), each matching its MD5;
    - the monitor's `set_link` takes the link down and up, which the PHY's interrupt
      brings to Linux;
    - `ip link set end0 down` and `up` run the driver's whole close and open again.
    The Linux check looks for both PHYs. With passt installed it runs with `--net` and
    checks port 1's link, address and gateway.

61. **SSH from this PC.** Flipper OS runs OpenSSH, socket-activated, on port 22.
    `run --ssh PORT` gives port 1 its network, as `--net` does, and passt forwards this
    PC's PORT to the device's port 22 (`-nic passt,tcp-ports=127.0.0.1/PORT:22`).
    passt bound the port on every interface until it was given the address; on
    loopback only, the device is not open to the LAN. The banner comes through,
    `SSH-2.0-OpenSSH_10.0p2 Debian-7+deb13u4`. The first connection waits for sshd to
    start, a few seconds here. How to log in is Flipper OS's business, since `user` has
    a password of its own: the console logs in by itself, and `passwd` there, or a key
    in `~/.ssh/authorized_keys`, opens SSH.

## USB (2026-11-25)

62. **The USB controllers, and the battery in Linux.** Both of the RK3576's DWC3 cores
    read 0, and dwc3 said "this is not a DesignWare USB3 DRD Core". The FUSB302's Type-C
    port waits for USB0's role switch, the charger's power supply waits for the Type-C
    port's, and the battery's waits for the charger's. So Linux had no charger and no
    battery, and FlipCTL had no power flow. A spec came first again, read from dwc3,
    xhci-plat, the PHY drivers and tcpm. Then `rk_dwc3.c`, a dual-role DWC_usb3 3.30a
    over QEMU's own xHCI:
    - **The core.** GSNPSID 0x5533330a. GHWPARAMS give a dual-role core (MODE 2): with
      MODE 1, USB0 would be forced to host and would never register the role switch.
      DCTL's soft reset is done at once; Linux resets the core through it on both
      ports. DSTS is halted while RUN_STOP is clear, commands are done at once, and
      GEVNTCOUNT reads 0, since no event is written. So a gadget binds and runs, and
      no host comes.
    - **The host role.** QEMU's xHCI sits at each controller's offset 0, with one USB 2
      and one USB 3 root port, one interrupter and 64 slots. A controller's other
      registers read 0. Two things were in the way:
      - **ERSTBA.** For DWC3, Linux writes it high dword first (its write-64-hi-lo
        quirk), and QEMU loads the event ring on the high write, so it read the ring
        from the new high half and the old low half. The first event would kill the
        controller. QEMU patch 0011 adds "erstba-hi-lo": the low write loads it, as
        on DWC3.
      - **Slots.** sysbus-xhci's defaults for intrs and slots do not survive the
        initialisation of the core it holds, which zeroes them; slots then reached
        realize as 0 and were clamped to 1. The second device got "No Slots Available"
        until both were set.
    - **The USBDP combo PHY** (USB0's USB3 PHY): its PLL lock (PMA 0x350 bits 7 and 6)
      and clock recovery (0xb84, 0x1b84) read as done. Linux polls them, and the first
      fails the controller after 100 ms.
    The result:
    - USB1's xHCI has two root hubs, and USB0 sits in its device role. With no
      role-switch-default-mode in the device tree, "none" is the device role too.
    - The FUSB302's Type-C ports register, and so do the charger, the battery
      (`bq28z620-0`, 79 %) and tcpm's source. FlipCTL's home screen fills in: the
      battery's temperature beside the SoC's, the power flow (-3.18 W), and the charge
      in its status bar.
    - Flipper OS's gadget (NCM, MTP and ACM) binds to USB0's UDC: `flipusb0` and its
      DHCP server are there, waiting for a computer. The computer on the USB-C port
      is still the MCU's.
    - A keyboard and a tablet plugged in from QEMU's monitor (`device_add usb-kbd`, on
      `usb-bus.1`, USB1's) are enumerated behind the hub QEMU adds to the one root
      port, and are input devices.
    One side effect: the USBDP PHY gives the DP controller its aux bridge, so DP now
    probes too, and its audio with it. As the audio stack starts, it probes that card
    in two bursts, about 60 errors a boot, and then stops:
    - "hdmi-audio-codec ... ASoC error (-22)": the DP codec will not prepare with no
      sink, as it would refuse on a device with nothing on DP;
    - "rockchip-sai ... Failed to idle FS": SAI6 is not modelled, and its FS-idle bit
      never comes.
    Linux now also has a seventh thermal zone, the battery's (25.1 °C). The Linux check
    now picks the TSADC's six by their type, and checks USB0, USB1 and the battery
    (27 checks). The UCSI error that remains
    ("flipper-one-typec: Failed to locate of_node") is Flipper OS's own: the MCU driver
    makes that cell from a child node of compatible "flipper,one-typec", which build
    2501's device tree does not have.

63. **A boot that never logged in (OS-02).** With USB in, one Linux check timed out
    waiting for the login, and a loop of boots stalled once in six. The kernel was
    fine:
    - the MCU had seen CPU state 3;
    - every core idled in PSCI's suspend, and TIMER0 was still re-armed;
    - UART0 had read the input sent to it;
    - a SysRq line came out at once.
    The console's getty had started, though ("Started serial-getty@ttyS0") and never
    written. Finding out why took a few tools, since the guest had no shell:
    - **SysRq.** A break from QEMU's monitor (`chardev-send-break`) and SysRq `w`
      showed nothing blocked. Flipper OS limits SysRq at run time (kernel.sysrq = 438),
      so `sysrq_enabled` was set to 1 in guest RAM through gdb, at the physical address
      that System.map and `kimage_voffset` give. A full `t` dump was then too big for
      the log buffer.
    - **Strings in RAM.** Searching the guest's RAM for agetty's own strings
      (/proc/PID/mem over QEMU's RAM block) found none, where a good boot has them:
      agetty had never been executed.
    - **The tasks' stacks.** The `(agetty)` task names led to `task_struct`s, and their
      saved fp (a pc in `__switch_to`) to stacks, read through the monitor with CPU 2's
      page tables (`x`) and named from System.map. Two waited in `flock`; one in
      `n_tty_write`, and its stack held ttyGS0's `tty_struct`.
    That is Flipper OS's (OS-02 in docs/FIRMWARE_BUGS.md). systemd holds /dev/console's
    lock while it sets up a getty's tty; the gadget's serial port has no room to write
    until a computer connects to the gadget; so its getty's setup blocks with the lock,
    and the ttyS0 and tty1 gettys wait for it. It is new here only because USB0 now has
    the device role that the gadget binds to. The Linux check masks that one getty on
    the kernel's command line, through the launcher's new `run --kernel-args`. The
    tools are a recipe for the next hang with no shell: a break with SysRq, a search of
    guest RAM, and stacks walked from `task_struct`s.

64. **A computer on Flipper OS's USB.** The MCU firmware raises USB20_SEL with the Linux
    side's rail, so on the device a computer plugged into the USB-C port while Flipper
    OS runs reaches the RK3576's USB0, not the MCU. Here it reached nothing. Now:
    - **The virtual PC drives either device.** `usb_host.c` drives a device controller
      through `fo_usb.h`: its pull-up, whether its CPU still has events to take, a bus
      reset, a detach, and SETUP, OUT and IN transactions answered with ACK, NAK, STALL
      or nothing. The MCU's USB is one; the board switches the PC between it and USB0
      as USB20_SEL changes. The PC itself:
      - takes packets of up to 1024 bytes (it had 64; high speed's bulk is 512) and
        sends OUT packets of the endpoint's size;
      - finds a CDC ACM function by its Union descriptor (Flipper OS's NCM data
        interface is class 0x0A too, and its endpoints were being taken);
      - says high speed over USB/IP for USB0.
    - **USB0's device role** (`rk_dwc3.c`), from a spec read in the 7.4-rc4 dwc3
      driver:
      - **Events.** They go into event buffer 0 as the core writes them, word by word.
        GEVNTCOUNT counts their bytes, and the driver's writes subtract. The interrupt
        is up while that is not 0 and not masked, ORed with the xHCI's.
      - **Commands.** Endpoint commands are done as they are written, and End
        Transfer's completion event comes when CMDIOC asks for it; without it, an
        endpoint is dead after its next disable.
      - **TRBs.** They are walked in memory: link and chained TRBs, a short packet
        ending a chain. A TRB done gets its size and control written back, never its
        buffer's address, since the SETUP packet is written there.
      - **EP0.** A SETUP is always ACKed, into its SETUP TRB. A data or status stage
        that finds no TRB gives one Transfer Not Ready, which is how the driver knows
        to start the status stage. SET_ADDRESS takes effect once its status stage is
        done.
      - **Speed.** DSTS says high speed. Its 4 (SuperSpeed) would have made the driver
        set EP0's packet size to 512, and the device descriptor's bMaxPacketSize0 to 9.
    - **Two bugs on the way, both the model's.** They were found with the guest's
      dwc3 trace events, enabled before the computer was plugged in, and the PC's
      state read with gdb (its last 16 transactions).
      - **Enumeration stopped at SET_CONFIGURATION's status stage.** The PC NAKed its
        status IN 1.2 million times, while Linux said "configured". The PC waits at
        most 10 ms for the driver after an event. Under TCG the driver's interrupt
        thread can take longer, so the PC sent the SETUP before the driver had given
        EP0 a SETUP TRB. The model held the SETUP, and the status IN then raised
        Transfer Not Ready ahead of the SETUP's Transfer Complete. The driver ignores
        one that comes before it expects it, and the hardware raises it once. Now a
        token to EP0 while a SETUP is held is NAKed with no event, and a held SETUP
        counts as an event still to take, so the PC waits for it.
      - **A replug in that state left EP0 stalled.** The driver had abandoned the
        transfer and stalled EP0, and the stall outlived the SETUP given after it.
        Now a SETUP given clears the stall. Also, a detach in the middle of a control
        transfer now raises the status stage's Transfer Not Ready the host would have
        raised. That way the driver's disconnect ends the transfer and gives EP0 its
        SETUP TRB again; otherwise it waits for the status stage forever.
    - **The result.** `37c1:f12f "Flipper FZCO" "Flipper One Composite Device"`, at
      high speed: NCM, MTP (FunctionFS) and ACM.
      - **Its serial port.** It is on usb.sock: Debian's getty, with its login prompt.
      - **USB/IP**, as the PC's kernel would take it (scripts/fo_usbip.py in
        userspace):
        - the device list says high speed;
        - a SET_CONFIGURATION on the configured gadget restarts its functions;
        - the ACM function gives the login prompt;
        - over NCM (alternate 1, NTB16 both ways), Flipper OS's dnsmasq offers 10.0.0.2
          (its own end is 10.0.0.1). It answers once flipusb0 has its address, about
          3 s after the link comes up, so a DHCP client's retries are needed.
      - **Unplugged and plugged in again.** Disconnect, then Reset and Connect Done,
        and it is configured again.
      The Linux check plugs a computer in, checks the enumeration, the state Linux
      sees, a line each way over ttyGS0, and the unplugging (31 checks).
    - **OS-02, confirmed.** With a computer able to reach the gadget, the bug's
      account could be checked: in 13 boots without the Linux check's mask, the 13th
      hung (its three gettys started, no login after 340 s). The panel link's `usb 2`
      then had the gadget configured, and the console logged in 2 s later, with all
      three gettys running. So the gadget's getty held the console's lock until a
      computer configured the gadget, as entry 63 read it.

65. **Sound.** Flipper OS's card "On-board Analog NAU8822" is a simple-audio-card. It
    pairs SAI2, a serial audio interface on the I2S link, with a Nuvoton NAU8822 codec
    on I2C6, and the codec is the link's master. Nothing answered at 0x1a ("Failed to
    issue reset: -6"), so there was no card, and SAI6 (HDMI's) logged "Failed to idle
    FS" at every boot. A spec came first, read from rockchip_sai, nau8822, pl330 and
    simple-card at the kernel's own revision. Then:
    - **`rk_sai.c`**, the three SAIs Flipper OS enables (0, 2, 6):
      - **Registers.** Those the driver reads from the hardware (its regmap caches
        the rest). VERSION is 0x23073576, so its idle flags are in STATUS. The flags
        are worked out from XFER; CLR's clears are done at once. FIFO interrupts are
        never raised (a gap here is the emulation's, not the program's).
      - **FIFOs.** 1024 words each way. DMA requests go to the PL330s' request
        inputs, which hold a channel at DMAWFP while high, and are driven again
        after their reset forgets them.
      - **Frame clock.** Its own as master (MCLK / (MDIV + 1) / (FW + 1)), the
        codec's as slave. While a direction runs, it is looked at every millisecond
        of virtual time: TX's frames go to the codec, and RX gets silence.
    - **`nau8822.c`**, the codec: its 9-bit registers over two-byte writes, a reset at
      any write to R0, and the defaults the driver assumes. As master it gives the
      link fs = IMCLK / 256 (MCLK, or its PLL, over MCLKSEL): 48 kHz as Linux sets
      it. Its DAC turns the frames SAI2 sends into QEMU audio at that rate, with the
      DAC's mute, power and volume and the louder of the outputs that are on.
    - **The launcher's `run --audio`.** The sound goes nowhere by default (QEMU's
      `none`, paced on the virtual clock), to a WAV file, or to a driver QEMU has.
      This QEMU has no PipeWire, PulseAudio or ALSA backend; their development
      packages were not installed when it was configured.
    The card is there, the HDMI one stops complaining, and a tone played with aplay
    comes out of the codec as it went in: 5 s of 1 kHz, no sample lost. Three things
    on the way:
    - **QEMU's PL330 runs ahead of its requests.** Its write queue holds 16 store
      instructions of a burst (8 words) each. So the channel can pass DMAWFP up to
      128 words before the stores land in the FIFO and raise its request. With a
      256-word FIFO and requests while two bursts fit, 360 words arrived in one
      gap, and the rest were lost: a 5 s tone played in 2.6 s. Now TX asks while
      256 words are free, and RX while 144 are there.
    - **A frame not yet in the FIFO is late, not silent.** The DMAC's ring always has
      frames (old ones, if the program is late), so a short FIFO means the emulation
      is behind. Those frames go when they come, up to 20 ms late, instead of as
      silence.
    - **The display link slows the sound, and the rest of the machine.** With
      FlipCTL running, the stream ran 15 to 20 % slow; without it, at speed (a period
      in 127 ms, not 125). The guest's DMA interrupts, traced in the guest, came up
      to 270 ms late, on any core, while a frame went to the MCU. That frame goes
      edge by edge through the MCU's PIO (host_spi.c): about 0.45 s of the host's
      time, with the BQL held by the main loop, every time FlipCTL draws (every 1 to
      2 s). Two small things in that path are fixed: the RP2350's interrupt routing
      looked up each core's NVIC input by name at every PIO step, and the PIO set
      its interrupt lines at every step whether they changed or not. The frame
      itself costs as much as before; making it cheaper is a task of its own.
    The SAI's ticks can be logged (`qom-set /machine/rk3576/sai2 verbose on` in QEMU's
    monitor). The Linux check plays a 2 s tone and measures it in the WAV file: 2 s
    of 1 kHz.

66. **The display link, and what held the machine up while FlipCTL drew.** Entry 65
    left the sound 15 to 20 % slow while FlipCTL drew, and blamed the display link.
    - **Where a frame's time went.** Sampled with eu-stack, the main loop spent 84 %
      of a frame running the MCU's PIO up to each of its 600,000 edges: all three
      blocks, twice an edge, a 64-bit division at every PIO step and a clock read
      at every edge. A frame cost 146 ms back to back over the host link, MCU alone.
    - **The wave** (`rp2350_pins_wave()`). The board hands the PIO a burst's lines as
      a function of time: their levels at any moment, and when one next has a
      level. A state machine reads its pins at its own time, and a WAIT for one of
      them goes on at the moment the wave brings it there, so a burst is one run of
      the PIO, not 2,000 of them. It is used only where nothing but the PIO looks at
      those pins (no listener, no interrupt, nothing on the chip driving them);
      otherwise the burst goes edge by edge as before. Also:
      - the cycle's length is worked out once per CLKDIV and clock;
      - a stalled machine looks again only when another changes pins or an IRQ
        flag, or the DMA moves a FIFO (every stalled machine stepped again after
        every step of another);
      - the interrupt lines are worked out when a FIFO or a flag moved.
      A frame now costs 71 ms instead of 146.
    - **A bug on the way, in host_spi.c.** "Active" goes down at t + 1 and the first
      clock comes 2 µs later. But a change behind the virtual clock is made at its
      present, and the bursts run behind it, so the sampler saw "active" a few
      microseconds after t + 1. It then joined the wave 3.7 µs (122 bits) into the
      frame: frames came 9 to 18 bytes short, and the firmware dropped them all
      ("Waiting for CPU screen…"). Edge by edge this never showed, because every
      edge was made at the present too. Now the first clock comes 2 µs after
      "active" really went down, and every frame shows pixel for pixel. The smoke
      test's frame caught it; a benchmark that looked only at its last frame had
      not.
    - **The sound was still behind, for two other reasons.** The SAI's tick log
      showed them:
      - **Three stalls of the main loop, about 50 ms each, in 10 s.** Each came
        just before a frame. Linux's SPI0 sends the 37 KB frame by DMA (DMAC0, a
        byte a beat), and QEMU's PL330 runs every channel until none can go on.
        So the whole transfer ran inside the guest's DMAGO register write, with
        the BQL held. QEMU patch 0012 bounds a run: at most 256 cycles per channel
        at a turn, and one such slice per channel in all. The rest runs from the
        DMAC's timer, at once.
      - **Then the DMA ran dry exactly at period boundaries.** Each dry spell
        started with whole periods of 6000 frames delivered. Linux's pl330 driver
        starts each period's program from its interrupt handler, and during a
        frame that came 13 to 115 ms late. The link's bursts held the BQL for 96 %
        of a frame's span, back to back, and the CPUs' device accesses (an
        interrupt taken among them) hardly got it between two. Now each burst
        waits as long as the last one took, so the link takes at most half of the
        main loop. On the wire, the clock pauses between bursts, as a DMA-fed one
        may.
    - **The result, with FlipCTL drawing.**
      - **The stream is at speed.** A 10 s tone's 480,000 frames went out in 9.995
        to 9.998 s of the SAI's time. Before, it ran 1.3 % slow, with 68 to 113
        ticks at the 20 ms late cap.
      - **Timed in the guest**, aplay's start and drain included, the tone took
        10.4 to 10.5 s, with a key tapped every 0.5 s too (11.4 to 11.9 s before).
      - **A frame now** costs the host about 70 ms with the MCU alone, or 140 ms
        with Flipper OS running, spread over about 300 ms.
      One play in six came out 0.3 s short at its end in the WAV; the others were
      whole. A steady tone cannot show where, since its periods line up with
      the buffer's.

67. **Exception returns without the BQL.** Sampled during entry 66's runs, the
    RK3576's cores waited for the BQL most in `helper_exception_return`. QEMU takes
    it twice at every exception return (each syscall's and interrupt's) to call the
    EL change hooks. On these cores those are the PMU's, for counters that count
    only at some ELs. With no counter enabled in PMCNTENSET they do nothing that
    matters: they set each counter's delta to the present count, and what enables a
    counter is a register write that does the PMU's bookkeeping itself. Linux
    enables none unless perf is used, and Flipper OS's kernel has no hard-lockup
    detector to use one. QEMU patch 0013 skips the hooks, and the lock, when the
    PMU's are the only ones and no counter is enabled, deciding once per return so
    that both hooks run or neither does.
    - **The lock waits.** In 80 samples of every thread during 8 × 200 `date`s at
      once, no core waited for the BQL there any more. What is left is the end of
      a run of guest code (`mttcg_cpu_thread_fn`), a few system registers, and
      device accesses.
    - **The times are loose.** Another job kept about two of this host's cores busy
      meanwhile (load 13), and the times varied widely on one build. The best of
      four rounds went from 14.8 to 6.9 s for 200 `date`s in a row, and from 5.9 to
      3.3 s for 8 × 50 at once. Login from the Linux check's kept card took 81 s
      once and 155 s another time, against 155 to 169 s before.
    The smoke test and the Linux check pass.

68. **The internal microphone.** The sound card's routing has the board's internal
    microphone on the codec's LMICP/LMICN, and the headset's on RMICP. Capture
    recorded silence: SAI2 filled its RX FIFO with zeros. Now:
    - **The SAI's receive side** takes its frames from a source, as the transmit
      side gives them to a sink. It packs them as RXCR says: 16-bit samples two to
      a word, the first in the low half.
    - **The codec's ADC** (`nau8822_adc`) is that source. Its left channel is a WAV
      file (`run --mic FILE.wav`, the codec's "mic" property: 16-bit PCM, its first
      channel, any rate, looped). It is taken as what the ADC gives at the codec's
      defaults: the input PGA at 0 dB, its +20 dB boost, the ADC at 0 dB. On that
      come the PGA's gain, the boost and the ADC's volume as Linux sets them.
      - **Silent** while that path is powered off (R2: the PGA, the boost stage,
        the ADC), not connected (R44), muted, or at volume 0.
      - **Restarted** from the file's beginning whenever the left ADC is powered
        on, so each recording starts there.
      - **The right channel**, the headset's microphone, stays silent.
    arecord in Flipper OS gets the file as it is: a 440 Hz tone at a peak of 0.04999
    (−26 dBFS) records at 439 Hz by sox's estimate and a peak of 0.049988. With
    amixer's PGA at +9 dB the peak is 0.14087, 2.818 times as much. The Linux check
    records 2 s from the file it gives `--mic`: 440 Hz at its level, and nothing on
    the right channel (34 checks).

69. **The headset's microphone, and a boot on a busy PC.**
    - **The headset's microphone.** The jack's headset is a four-pole one, so its
      microphone is there while a headset is in and no button on its cable is
      held (a button shorts or swamps it). The board now tells the codec, and the
      codec's right channel (RMICP) hears the same `--mic` file through the right
      PGA, boost and ADC volume (R46, R48, R16) and R2's right-hand power bits.
      The Linux check plugs a headset in over the panel link and records the
      file's level on the right channel, then pulls it out and records nothing
      (35 checks).
    - **Devices get 5 minutes to show up.** With this PC's other work taking
      over twelve of its sixteen threads (load 17 to 20), a reboot's second boot
      waited for the partitions' `/dev/disk/by-uuid` links. udev's coldplug of
      the emulated board was still running after systemd's 90 s device timeout,
      so `/home`, `/var/log` and `/boot` failed and Flipper OS went into
      emergency mode. The launcher now adds
      `systemd.default_device_timeout_sec=300` to the kernel's command line, as
      it adds the performance governor: a real device's partitions are there in
      seconds, so the longer wait changes nothing there.
    - **DP0's sound card fails.** In the same runs, something in Flipper OS's
      user session kept preparing DP0's card, dozens of times a second, and each
      try failed: "dw-dp 27e40000.dp: unsupported DAI 6", then "ASoC error (-22)
      at snd_soc_dai_prepare() on spdif-hifi". The device tree puts that card on
      the DP codec's S/PDIF DAI (6 is HDMI_SPDIF), which this dw-dp driver does
      not take. What retries it is still to be found.

70. **PCIe0 and the M.2 slot: an NVMe.** Flipper OS's device tree enables PCIe0
    (rockchip,rk3576-pcie: a DesignWare core, one lane) with its PHY on combo PHY 0.
    PCIe1 and both SATA ports are off. A spec came first, read from
    pcie-dw-rockchip, the DesignWare host core and the naneng combo PHY, checked
    against the target kernel's binary. QEMU's DesignWare host (i.MX7's) fits with
    a few things around it:
    - **Rockchip's registers** (PCIE_CLIENT_*, at 0x2a200000):
      - **LTSSM_STATUS** says link up, in L0 (0x00030011), once GENERAL_CON's LTSSM
        enable is set and the slot has a device. An empty slot has no link, and
        Linux then finds an empty bus.
      - **INTx.** The legacy status is INTA-D as QEMU's host raises them, and the
        legacy interrupt (SPI 280) is those not masked. The iMSI-RX goes to SPI 283.
      - **The PHY** and its GRF take writes as unimplemented registers; nothing
        is polled for PCIe.
    - **The core's version register** (0x8F8) says 5.40a. At 0, Linux sets ATU_TD
      in each window's CR1, and QEMU's host then takes its memory windows for
      config windows.
    - **The devices' DMA** reaches DRAM 1:1, as the core passes through what no
      inbound window takes. With no dma-ranges, Linux programs none, and QEMU's
      host had no path to memory at all.
    - **A bug the first boot showed.** QEMU keeps the port-logic registers
      writable, so the iATU's UPPER_LIMIT (0x924) kept the all-ones Linux probes
      it with. The region limit came out as 2^64 − 1, and the size of each window
      (the smaller of that + 1 and the range's) as 0. The MEM window failed with
      −22, and the controller with it. UPPER_LIMIT is now read-only 0: windows of
      up to 4 GiB, which all of Flipper OS's are.
    `run --nvme [FILE]` puts QEMU's NVMe in the slot (`bus=dw-pcie`). Its disk is
    a raw image, by default the device's nvme.img: a blank 256 GB, sparse, the
    first time. Linux finds the root port (16c3:abcd) and the NVMe behind it
    (1b36:0010), and `/dev/nvme0n1` is a 256 GB disk. Its queues take their
    interrupts as MSI-X through the iMSI-RX, and 4 MiB written with O_DIRECT read
    back the same. The Linux check does the same (37 checks).
    - **The Linux check on a busy PC.** With this PC's other work running, Flipper
      OS took 565 s to its login (60 to 160 s on an idle one), and the reboot's
      second login missed its fixed 600 s. The check now times the first boot
      and stretches every later wait by as much as that boot was over 200 s
      (400 s for a first boot): 2.8 times here, and only the console's 60 s
      "shell answers" was still fixed (now stretched too).

71. **The HDMI port: Flipper OS's console on a monitor.** Until now the RK3576's
    display path read as unimplemented registers. rockchipdrm still bound (card1),
    but its IOMMU failed its reset test at every resume ("Error during raw reset"),
    no monitor was ever found, and `fbcon=map:1` sent the console to an fb1 that
    did not exist. A spec came first, read from Flipper's own kernel
    (flipperdevices/flipper-linux-kernel at 08a94c1da821, which carries HDMI 2.1
    changes mainline does not). It found no risk to the panel: FlipCTL picks its
    DRM device by driver name, and rockchipdrm's card number is fixed before any
    display register is read. Now:
    - **`rk_iommu.c`**, Rockchip's IOMMU (v2), for the VOP's (two banks) and the
      video decoder's:
      - DTE_ADDR is kept as written, and a forced reset clears it (the reset
        test checks both).
      - Paging and stall follow their commands at once.
      - Its master's addresses are translated through the two-level table, with
        v2's 40-bit encoding. The decoder's "Enable paging request timed out" is
        gone too.
    - **`rk_vop2.c`**, the VOP2:
      - VERSION_INFO is the RK3576's.
      - REG_CFG_DONE holds a port's "done" until its next frame start, and reads
        back without its write enables (the driver's set-bits skips a write that
        changes nothing).
      - The interrupt registers are write-masked.
      - A video port out of STANDBY runs at 60 frames a second, raising FS and
        FS_FIELD; a STANDBY stops it, with DSP_HOLD_VALID. The tick runs only
        while something waits for it.
      - Video port 0 (HDMI's) is QEMU's first graphic console. It is composed
        only when asked (a screendump): the windows its OVL_LAYER_SEL stacks,
        read through the IOMMU.
    - **`rk_hdmi.c`**, the HDMI transmitter. Its DDC master does one byte per
      operation and gives the monitor's EDID at 0x50, NACKing anything else. The
      EDID is QEMU's, its preferred timing replaced with CTA-861's 720p60.
    - **In `rk3576.c`**:
      - the hotplug line in the IOC GRF (its level, a pending change, mask and
        clear, SPI 367);
      - the HDMI PHY's registers, kept, with its GRF status locked while CON0
        enables its PLL;
      - the VOP's interrupt and its IOMMU's ORed onto SPI 342.
    - **The board.** `run --hdmi` has a monitor in the port from the start; the
      panel link's `hdmi 1|0` plugs one in and out; `shot --hdmi FILE.png` takes
      the picture (QEMU's screendump).
    Three model bugs on the way, each found from what Linux showed:
    - **800x600, not 720p.** QEMU's EDID describes 1280x720 with a timing of its
      own (an odd pixel clock), which the HDMI PHY's rate table does not have.
      Linux left that mode out and took 800x600. The preferred timing is now
      CTA-861's 720p60 (74.25 MHz).
    - **DDC transfers that never started.** After a NACKed transfer the driver
      only soft-resets the I2C master, without clearing its operation bits. The
      model started a transfer only when those bits went from 0 to set, so the
      next one never did. They now clear themselves when a transfer is done, and
      with the soft reset.
    - **255 EDID extensions.** QEMU's generator counts extensions up from what byte
      126 already holds, and the model had filled the buffer with 0xff first. Linux
      then read 255 invalid extension blocks, 32,768 single-byte transfers per
      EDID read. The buffer is zeroed first now.
    With a monitor from the start, Linux finds HDMI-A-1 connected with 1280x720
    first, lights it, and fbcon puts tty1 there as fb1 (rockchipdrmfb). The panel
    stays fb0, and FlipCTL keeps drawing on it. `shot --hdmi` shows Debian's login
    prompt on tty1. The Linux check now has a monitor in from the start and
    checks:
    - the mode, the console's fb1 and the panel's fb0;
    - a picture that is not black;
    - Linux seeing the monitor pulled out and plugged in again.
    All 40 checks pass, the reboot and the power cycle included.

72. **DP0's sound card, corrected.** Entry 69 blamed DP0's failing card ("dw-dp
    27e40000.dp: unsupported DAI 6") on Flipper OS, saying its device tree puts the
    card on an S/PDIF DAI that the DP driver does not take. That was wrong.
    - **The driver does take S/PDIF.** First it reads the controller's CONFIG_REG1,
      whose AUDIO_SELECT (bits 2:1) says which audio interfaces the IP was built
      with. The emulator's DP controller read 0 there, which means "I2S only".
    - **What kept trying it** is WirePlumber, in the user session. As it starts, it
      probes every PCM of every card: 60 prepares of DP0, all refused. DP0 is also
      ALSA's card 0.
    - **The fix.** The DP controller is still unimplemented registers, except
      CONFIG_REG1, which now says I2S and S/PDIF (2). No more errors, neither at
      boot nor at a restart of WirePlumber.
    - **What follows from it.** WirePlumber now lists the card ("DisplayPort Digital
      Output") and makes it the default sink, ahead of the NAU8822's analog output.
      Nothing tells it that no DP monitor is there: simple-card gives the DP codec
      no jack. The device would most likely do the same; that is Flipper OS's
      policy, not the emulator's. The Linux check plays to `hw:NAU8822` directly.

73. **The HDMI picture, live.** `run --vnc PORT` gives QEMU's first graphic console,
    the HDMI port's picture, to a VNC viewer at 127.0.0.1:PORT (this PC's loopback
    only). It is composed when the viewer asks, as for a screenshot. QEMU's VNC
    server needs a keymap. The build made none: its keymaps are targets of their
    own, and only the emulator and qemu-img were built. scripts/setup_qemu.sh now
    builds en-us too, and the launcher says so if it is missing. A minimal RFB
    client gets the handshake, the console's size and a frame: 640x480 and black
    with no signal.

74. **The microSD card, at speed.** Flipper OS now boots with no failed unit. The
    kernel's remaining complaints are ones the device would print too: no GPU
    model, by plan; no UCSI in the MCU firmware, whose registers at 0x0500 are only
    reserved, so flipper-one-typec gives up with -ENODEV; supplies the device
    tree does not name. That left speed. Its root, the microSD card, was the slow
    disk: raw 1 MiB reads at 33 MB/s, against 53 for the UFS and 65 for an NVMe.
    - **Where the time went.** Sampling QEMU during the reads found the vCPUs
      mostly idle, so the cost is per request. Inside the guest, mmc's
      tracepoints time a 64 KiB request at 1.5-2.8 ms from start to done (median).
      Most of that is the guest's own path under emulation. On a loaded host it
      is 7-20 ms, and moving the interrupt to another CPU changes nothing. The
      dw_mmc driver's "Interrupt latency" warnings are the same thing: its
      watchdog finds CMD_DONE latched and the handler more than 10 ms away.
    - **What the model added.** QEMU's card gave CMD18's data one byte per call,
      and took CMD25's the same way. That is a million calls through its checks
      for each megabyte, inside the controller's register write, with the BQL
      held. QEMU patch 0014: a call moves what is left of the block. A block's
      start (its address checked, for a write its protection) and its end (the
      block read or written, the count of blocks, the state) are as they were.
    - **Now:** raw 1 MiB reads at 48 MB/s. 64 MiB written through the root file
      system with fsync goes at 46 MB/s, and reads back with the same checksum
      after the page cache is dropped. Small requests are as before: the guest's
      own path dominates them.
    - **The smoke test.** Its last check read the MCU's log while the firmware was
      starting again, and once took the CPU app's half-written "... but sel" for
      an error it does not know. It now leaves out a last line with no end yet.
      (The MCU firmware here is now dev-25112026-2e3290e4, which passes.)

75. **The boot through U-Boot.** The card image carries the device's boot chain: the
    boot ROM's ID block at sector 64 (TPL with the DDR blob, then SPL), and at sector
    16384 a FIT, u-boot.itb, with TF-A's BL31 in three parts, U-Boot 2026.10 and the
    device trees of both board revisions. `run --uboot` starts the RK3576 at U-Boot
    proper, and the machine does what comes before it, at each start:
    - **SPL's part.** It reads u-boot.itb from the card. It takes the configuration
      whose compatible names the board's revision (the machine's `rev`). It puts
      U-Boot at its load address (0x40800000), and that configuration's device tree
      right after it, where U-Boot looks for its own. TF-A's images it leaves: the
      machine is TF-A (QEMU's PSCI, the SCMI server). A U-Boot written to the card is
      the one the next start runs.
    - **The DDR blob's part.** U-Boot takes the DRAM's size from PMU1_GRF's OS_REG2/3,
      and its banks from an ATAG_DDR_MEM at the top of TF-A's 2 MiB. The PMU GRFs were
      unimplemented: zeros, which read as 256 MiB of DDR4. They now keep what is
      written (their OS_REGs whole), through a reset of the SoC but not a cut of its
      supply. The machine writes both: 4 GiB, one bank.
    - **TF-A's part.** CPU 0 starts at U-Boot's entry at EL2, as BL31 hands over to
      BL33.
    From there U-Boot does what it does on the device. It finds the RK806, the card,
    the Flipper's buttons (through the MCU) and its screen (a 256x144 framebuffer,
    through the display link and the MCU). Its bootcmd scans for boot entries (five
    profiles on the card, two kernels each) and shows `bootflow menu` on the Flipper's
    screen. The menu has no timeout: the pad's keys pick an entry, and leaving the
    menu only runs the scan again. U-Boot loads the kernel, initrd and device tree
    from the btrfs root, and starts Linux with the entry's own options and all of the
    DRAM past TF-A's 2 MiB. Flipper OS reaches its login.
    - **The TRNG.** U-Boot asks its DRNG (CTRL bit 3, the data at 0x70), where Linux
      asks its TRNG (bit 4). The model answered only Linux's, so U-Boot's read timed
      out (-110) and the kernel had no seed for KASLR. It answers both now, and
      acknowledges every request.
    - **The UFS: QEMU patch 0015.** U-Boot scans the UFS LUN by LUN. A command to a
      LUN with no logical unit failed the transfer, 126 errors on one scan, where a
      device answers it in SCSI: INQUIRY with qualifier 011b and type 1Fh, anything
      else LOGICAL UNIT NOT SUPPORTED. And the configuration descriptor, whose length
      U-Boot reads as it starts the host, was not there. Both are answered now.
      Left: "invalid UFS version 0x410", QEMU's UFSHCI 4.1, which this U-Boot does not
      list.
    - **Its keys, slowly.** U-Boot looks at the Flipper's buttons (the MCU's, over
      I2C) between redraws of its screen. A redraw sends the whole framebuffer to the
      MCU over SPI, a word at a time: 57-136 ms here ("cyclic function video_idle
      took too long"), against a few ms on the device. So a short press can fall
      between two looks and be lost, and a longer one be seen as held and repeated:
      one pick of the 7th entry got the 8th. In the window, a key held a little
      longer does it. The check reads the selection off the screen after each key.
    - **Not the emulator's:** "Net: No ethernet found". This U-Boot has no network
      driver. And four of the menu's nine entries, the 6.1.172 kernel's, cannot
      boot: their `vmlinuz` is that kernel's configuration, and their device-tree
      directory has no Flipper One tree ("Bad Linux ARM64 Image magic!"). Read from
      the build's image with `btrfs restore`, outside the emulator, it is the same:
      Flipper OS's OS-03 (docs/FIRMWARE_BUGS.md).
    - **The check.** `scripts/linux_check.py --uboot` covers the boot chain: SPL's
      part, the 4 GiB, the menu on the screen and the keys, the kernel with a KASLR
      seed and the whole DRAM, the login with the entry's own command line, and a
      reboot back through U-Boot's menu to the kernel. It passes, 15 checks
      in about 6 minutes. A computer is on the USB-C port from the start, since the
      boot entry's options mask no getty (OS-02).

76. **Ethernet port 2, on a LAN of its own.** The second port had its PHY but no
    network. QEMU's NICs went to the GMACs in the order of the `-nic` options, so the
    second port could not have one alone. The SoC now also names the ports' NIC
    models, gmac0 and gmac1, so that a NIC can say which port it is for.
    - **`run --lan`** gives port 2 a cable to a socket, devices/NAME/lan.sock: QEMU's
      stream netdev, as its server. (`-nic` cannot name a stream's address, so it is
      `-netdev` and `-net nic,netdev=lan,model=gmac1`.) Whoever connects is at the
      other end: another VM, or scripts/lan_host.py. That is a small host in Python.
      By default it is the LAN's DHCP server and gateway: 192.168.77.1, offering .10.
      With `--client` it is a DHCP client of the Flipper's, for its Router profile.
    - **The cable.** The PHY had a link whenever the port had a backend. A stream's
      backend is there before anyone connects. So the link now also follows the
      backend's own state, which QEMU's stream backend changes as a client comes and
      goes, without telling the NIC. The GMAC looks each second, as a PHY sees a link
      come and go, and its INTB tells Linux.
    - **Flipper OS** (Minimal) takes 192.168.77.10 on end1 by DHCP, with a route
      through 192.168.77.1, beside port 1's passt network. The LAN host's ping is
      answered, and so is the Flipper's ping of it. The Linux check now has port 2
      on that LAN.

77. **The MCU's firmware, updated from Flipper OS.** Flipper OS's kernel has an
    update path for the MCU, in its `flipper-one-fw-update` driver. An image (a UF2,
    or raw) written to the firmware class, `/sys/class/firmware/flipper-one-mcu/`,
    goes to the MCU over the I2C link in 256-byte blocks. Each goes to the window at
    0xf040, with a CRC, commands and a status at 0xf000. The MCU's updater writes it
    to its inactive slot. At Linux's next reboot or power-off, the MCU cuts the
    host's power and asks the boot ROM for a flash-update boot of that slot. The new
    image has to "buy" itself from the boot ROM, its try-before-you-buy, before the
    boot ROM's watchdog runs out, or the boot ROM reverts it.
    - **It works as it is.** The emulator needed no change. Flipper OS fetched the
      MCU's older build (87f6cca3, 1.1 MB) over port 1's network, from this PC's
      loopback through passt's gateway. The upload took 5 minutes, about 3.7 KB/s:
      the I2C link carries it a byte at a time, each an interrupt on either side.
      It was staged in slot B. At the reboot the MCU booted the staged image
      ("Booting the staged image at 0x00782000"), the boot ROM's flash-update boot
      started it, and it bought itself 323 ms in ("Flash-update boot: committing new
      image", "Current FW slot: B"). The MCU then powered Linux again, which read
      slot B. So the real boot ROM's partition table, flash-update boot and explicit
      buy all run on the RP2350's model.
    - **The check.** `scripts/linux_check.py --mcu-update` does it with the MCU's
      own build. It checks the updater's answers, the upload and the staging, the
      boot ROM's switch and the buy, and Flipper OS reading slot B and a
      flash-update boot after it.

78. **U-Boot's menu, lighter; and the Desktop profile.**
    - **The Desktop profile**, U-Boot's first entry, boots in the emulator. SDDM
      starts, and a Plasma Wayland session on the HDMI seat, with no failed unit. The
      login came at 7 minutes on a quiet PC and 13 on a busy one. Ten minutes in,
      its desktop was not on the monitor yet: KWin had set no framebuffer of its
      own, and the DRM state was still the console's (XR24, linear, 1280x720). With
      no GPU, Plasma draws with llvmpipe, whose code TCG then runs: slow enough that
      this waits for a long run on a quiet PC.
    - **U-Boot's keys.** QEMU sampled while U-Boot sits at its boot menu: its core
      waited on the BQL in more than half the samples, inside MMIO accesses, while
      the main loop ran the MCU's PIO capture of the display link's frames. U-Boot
      redraws its unchanging menu five to six times a second. Each frame is 37 KB,
      written a word at a time into SPI0's FIFO, and each was captured whole: read
      from the counters with gdb, 61 frames in 11 s, 4 of them dropped.
    - **The change.** The machine no longer sends a frame that is the same as the
      last one sent within a second: the MCU's screen would not change, and the
      capture is its costliest work. One a second still goes. At the idle menu that
      is one frame sent a second, the other five or six skipped, none dropped, and
      U-Boot draws faster with its core less often waiting. FlipCTL's frames under
      Linux go the same way when they repeat.
    - **And now its keys repeat.** U-Boot, quicker, saw the check's 0.25 s key held
      long enough to repeat it. The check saw the selection reach its entry, pressed
      OK, and booted the next one (one of OS-03's, which does not boot). It now
      holds a key 0.15 s, and presses OK only once the selection has stayed on its
      entry for 1.5 s. The checks pass: the smoke test, the Linux check
      (41, FlipCTL's drawing and its key among them) and the U-Boot one (15).

79. **The MCU's RPC: its screen, streamed.** The firmware's CLI has `rpc`: after a
    ready byte (0xFD) it talks the protocol of flipperdevices/
    flipperone-mcu-protobuf. Messages go each way after their length, a varint. A
    `StartVirtualDisplayRequest` gets a `Frame` for each change of the screen (258x144,
    8-bit grey, sent PLAIN). `ButtonEvent`s and `TouchEvent`s are injected as given:
    a key is PRESS, SHORT and RELEASE, sent by the computer, since the firmware derives
    nothing from them. It is what a computer's app would use, over USB.
    scripts/fo_rpc.py speaks it, with the standard library only: frames to PNGs, keys
    pressed, the session closed.
    - **The stream works.** Over the CLI's UART, at its 115200 baud, a frame takes
      about 3.5 s. Each is the firmware's own canvas, whose columns 1-256 are the
      screen's, pixel for pixel: the smoke test now checks that.
    - **The firmware's FW-02.** A frame drawn while one is still on its way is lost.
      `rpc_screen_fb_callback()` only tries the stream's mutex and returns without a
      copy or a flag, and the thread holds that mutex through a whole send. A
      screen that then stays as it is never reaches the computer. Over the UART
      that is most changes.
    - **Keys over the UART.** Injected while frames go, they came late or not at
      all: Settings, pressed through the RPC, showed its key pressed and opened its
      menu only seconds later, or not in 10 s. The firmware's UART transport moves
      received bytes into its pipe from its interrupt. So where the keys wait (the
      firmware's input or GUI threads, or the RP2350's UART under a steady transmit)
      is not found yet. The smoke test checks the stream alone.
    - **Found on the way:** a session closed while a frame is on its way still
      sends the rest of it before the CLI's prompt comes back. The smoke test waits
      for that prompt.

80. **The Desktop profile's 10-bit framebuffers.**
    - **What the 45-minute run found.** KWin had set its own framebuffers: Cluster0
      at 1280x720, and a 32x32 cursor on Esmart0. Both are AR30 (ARGB2101010):
      KWin takes 10 bits where a plane offers them, as the VOP2's cluster windows do.
      The VOP2 model drew window formats 0-2 only (ARGB8888, RGB888, RGB565), so the
      monitor showed none of it. It now draws format 3 too, the 2101010 kind (AR30
      and XR30, and with red and blue swapped AB30 and XB30), at its top 8 bits.
    - **Plasma itself does not come up here.** plasmashell never finished starting:
      its user service's start timed out each time, about 40 s (27 s of CPU), and
      systemd restarted it 53 times in 45 minutes. kded6's EGL had no GPU to open
      ("failed to get driver name for fd -1"): Mesa draws with llvmpipe, which TCG
      then runs. Under TCG the Desktop profile is past use. That is not the
      emulator's to change: a drop-in with a longer TimeoutStartSec would let it
      come up, slowly.
    - **A check of the formats.** A DRM client in Python (raw ioctls: a dumb buffer,
      ADDFB2, SETCRTC) puts four bands (red, green, blue, 50 % grey) in a given
      format on the HDMI connector's CRTC, and the host samples the picture.
      XR24, AB30 (10-bit, red and blue swapped), RG24: (255,0,0), (0,255,0),
      (0,0,255), (128,128,128). RG16: (248,0,0), (0,252,0), (0,0,248), at 565's
      precision. AR30 and XR30, red and blue in their place: the same four.
    - **Sampled wrong first.** QEMU's screendump PNG filters its rows (Up, Paeth),
      and a reader that skips only the filter byte read the bands as black. The
      Linux check's "not black" counts filtered bytes on purpose: every filter
      makes a black picture all zeros. For colours, a reader has to undo them.
    - **The Linux check** now shows AR30 bands this way, after the console's
      picture (scripts/drm_bands.py, sent in over the console), and reads the
      four colours back with the filters undone. It passes (42 checks).

81. **Fewer cores, quicker.**
    - **What idling costs.** Idle, an MCU-only device costs this PC 0.15 of a core.
      Flipper OS, a minute and a half after its login, costs about 1.2. That was
      measured from QEMU's threads' CPU time over 30 s. Its eight cores each take
      about 100 timer interrupts a second, and IPIs for the scheduler's idle
      balancing and its wakeups on other cores (the IPI tracepoints' stacks:
      `sched_balance_trigger`, `ttwu_queue_wakelist`). That is ordinary SMP Linux,
      but under TCG each interrupt is dear: the guest spends 5 % of its time in hard
      interrupts. FlipCTL redraws about every 1.5 s, each frame new (its power and
      temperatures change).
    - **Linux on four cores** (`maxcpus=4`) reaches its login in 98-104 s, against
      133-170 s with eight, and idles at 0.9 of a core against 1.2-1.3. On two cores
      it is 106 s and 0.8. The eight cost each other more under TCG (the BQL, the
      IPIs) than their parallel work gains them.
    - **`run --linux --cpus N`** gives it, as `maxcpus=N`, for the direct boot only:
      through U-Boot the kernel's options are the boot entry's. The default stays the
      device's eight, and the checks run with eight.

82. **MASKROM_EN: a question for the board.** The MCU's Settings have Maskrom.
    - **What the firmware does.** Its Host service cuts the RK3576's rail. That
      resets the main expander, whose outputs are then written as
      VCC5V0_DEV_S0_EN alone. Then it raises the rail, USB20_SEL and MASKROM_EN
      (pin 15) in one write, and lets MASKROM_EN go a second later.
    - **Modelled as a strap,** the one the boot ROM samples at its reset (the
      RK3576 waiting in its USB download mode, starting nothing), it worked: the
      menu's Maskrom left the RK3576 there, with no kernel.
    - **But the first start is the same.** At the MCU's own boot, the main
      expander's init reads the output register and writes it back with
      VCC5V0_DEV_S0_EN. A PCAL6416 resets that register to all ones, so the rail
      and MASKROM_EN came up together, and the strap model left that first boot in
      MaskROM too. Electrically the two starts are one. On the device either both
      are MaskROM, and Linux would not start after the MCU's reset until a power
      cycle, or neither is, and the menu's Maskrom would do nothing.
    - **Left open.** Which of the two it is, the board's schematic would say. The
      strap is left unmodelled meanwhile: the RK3576 boots on. This is a question
      for the hardware, not a bug recorded.

83. **gdb: the MCU first again, and `./flipperoneemu gdb`.**
    - **The stub's processes.** QEMU's gdb stub has a process for each CPU
      cluster (pid: the cluster's id plus one) and a default one for cores in
      none, and attaches the first by pid when gdb comes.
    - **What went wrong.** Since the RK3576 came, its two clusters (ids 1 and 2)
      were pids 2 and 3. The MCU's Cortex-M33s were in no cluster, so they were
      the default process, pid 4. `run --gdb` and a plain `target remote`
      therefore got the A53s, and with the MCU's ELF loaded gdb gave up with
      "Remote 'g' packet reply is too long".
    - **The fix.** The RP2350's cores are cluster 0 now, which rk3576.c's
      comment had taken for granted, so the MCU is pid 1 and is attached at once.
      The cluster is realized after the cores, as hw/arm/armsse.c does it,
      because an ARMv7M makes its CPU as it is realized. TCG took the cores'
      index then, so their translated code keeps its tag, and only the stub sees
      the change.
    - **The command.** `./flipperoneemu gdb` connects with the firmware's ELF and
      the boot ROM's symbols. `--linux` attaches the RK3576's clusters as
      inferiors 2 and 3, and `--` passes gdb more (`-- -batch -ex bt`). The stub
      now listens on 127.0.0.1 alone; before, it listened on every interface.
    - **Checked.**
      - A plain `target remote` has the two M33s, core 0 in
        vPortSuppressTicksAndSleep (furi_hal_os.c:70).
      - `gdb --linux` has three inferiors, the A53s and A72s with their threads.
      - After gdb detaches, the MCU answers its CLI.

84. **The RPC's keys; a PL011 that stopped the machine; four firmware bugs.**
    - **Keys arrive at once.** Timed against the screen itself (the panel link), not
      the stream: Power and Back by turns on the MCU's desktop, through the RPC.
      Over the UART and over USB, with the screen streamed and without, each took
      effect within its 0.15 s press, ten of ten in each, as long as the program read
      what came back.
    - **Without a reader, nothing at all.** A program that stopped reading its
      socket, as fo_rpc's `--press` does between keys, filled it. QEMU's PL011 hands
      each byte to its chardev with `qemu_chr_fe_write_all()`, which waits for the
      chardev with the BQL held. So at the firmware's next byte the whole machine
      stopped: every CPU and the main loop, until the program read. That was log
      79's "late or not at all", not the firmware.
    - **The fix: QEMU patch 0016.** A PL011 property, `tx-buffer`: what the chardev
      cannot take waits in a buffer (1 MiB for the RP2350's UARTs), and past it is
      lost, with a warning, as on a line that nobody reads. The RK3576's UARTs are
      QEMU's 16550, which waits for its chardev without the BQL: a program that
      stops reading linux.sock still stalls Linux's console, not the machine. That
      one is left open.
    - **USB needs the Linux side off.** While the Linux side has power, the board's
      mux gives the USB-C port's data to the RK3576, so a computer reaches the MCU's
      USB only with the Linux side stopped, as on the device.
    - **FW-03, the close request.** The `rpc` loop's 50 ms "wake-up" never happens:
      `pipe_receive()` returns only with its bytes or a broken pipe. So a close
      request takes effect at the next byte, which is then lost (log 79's garbled
      CLI after a close).
    - **FW-04, input before the session.** Bytes that come with DTR's rise are handled
      before the session exists and left in TinyUSB's FIFO. TinyUSB arms the OUT
      endpoint again only when a whole packet fits, so the port takes nothing more
      until the MCU restarts.
    - **FW-05, output in flight at a close.** A packet in flight when the port closes
      completes when it opens again. If its TxDone is handled before the session
      exists, `is_currently_transmitting` stays set and every later session is mute
      (the smoke test's old note about "a transmission left half-read").
    - **FW-06, a message cut off by the session's end.** It is decoded as an empty
      one and logged as an error. That turned up in the smoke test now and then:
      fo_rpc's byte after a close request came while the request still waited behind
      a stop of the stream, and so went to the RPC as a length.
    - **How they were found.** With `./flipperoneemu gdb` (log 83): TinyUSB's FIFOs
      and endpoint states, the CliVcp's fields (through the CDC driver's
      `cb_ctx[0]`), FreeRTOS's task lists and a task's stack, beside the CLI's `top`.
      For FW-06, a breakpoint at the log line, its Python dumping the bytes the
      decoder had taken, in a smoke test run with its new `--gdb PORT`.
    - **scripts/fo_rpc.py steps round them.** Over USB it waits for the session's
      banner before it writes. Its close stops a stream and reads it to its end,
      then sends the request, a byte half a second on, and reads to the prompt.
    - **The smoke test checks keys now.** In the desktop's Power tab, Down, Up and Back
      through the RPC each change the screen; the menu holds still where the
      desktop's sleeping face moves. On an error in the log, it prints the lines
      before it.

85. **MASKROM_EN after all: the main expander's pulls, its first start, its RESET.**
    - **The answer to log 82.** The firmware does not read the main expander's
      output register at its start. It reads the pins (`read_input() & 0xFF00`)
      and writes back what it finds, so across an MCU restart the expander keeps
      driving what it drove. From a cold start its pins are inputs, and what it
      reads is the board's pulls. The model had all sixteen pulled up, so every
      start found the rails, the USB mux, MASKROM_EN and the GPIO port's power
      on, and took that for a running host. The enables (8-15) must be pulled
      down on the board: otherwise every cold start would power the RK3576 into
      MaskROM. The docs say BOOT0 (MASKROM_EN) "can force the CPU into MaskROM
      mode": it pulls the RK3576's SARADC_VIN0_BOOT to ground, which its boot ROM
      reads at reset.
    - **Modelled so.** The enables are pulled down, the inputs (faults,
      interrupts, power-goods) pulled up. MASKROM_EN is a strap read when the
      RK3576's rail comes up: with it, its boot ROM waits in its USB download
      mode, which is not modelled, and nothing runs.
    - **The emulator's start.** A cold start would leave Flipper OS off until
      someone chose Start Flipper OS in the Power tab (only that menu and the
      firmware's "host is powered" start the CPU app). So the machine starts as
      the device is found in use: Flipper OS on, its MCU starting, as after an
      update. Its main expander's first reset leaves USB20_SEL,
      VCC5V0_DEV_S0_EN and the rail driven, and the firmware takes its "Host is
      powered" path. After the board's power is cut (`power reboot`, ship mode)
      it starts cold. So does a start with BOOTSEL held: a mux left on the Linux
      side would keep the USB-C port from the boot ROM.
    - **A RESET glitch, found on the way.** The firmware's open-drain setup of
      GPIO38 and GPIO43, the expanders' RESET lines, sets OUTOVER low before it
      lets the pin go, so it drives them low for a few instructions. The model
      reset the chips on it at every MCU start: the main one's rails went with it,
      where the firmware has a powered host run on across an MCU restart. The
      all-pulled-up expander had hidden it. Now a low resets them only once it has
      lasted 100 µs; the firmware's own resets hold it 50 ms.
    - **Checked.** Linux boots at the start (the RK3576 at 40 ms). Stop turns it
      off. The MCU's Maskrom leaves the RK3576 in MaskROM, with no kernel, the
      expander going 0x800, 0x9900, 0x1900 a second on. The Maskrom app's Stop,
      then Start Flipper OS, boots Linux again. The smoke test passes, three of
      three; the Linux check (42 of 42), its MCU update from Flipper OS (the MCU
      restarting under a running host) and its U-Boot path pass.
    - **BOOT1, looked into.** The MCU makes it as a 12-bit, 2 kHz PWM on GPIO4,
      eleven ladder levels, 0 V by default; it reaches the RK3576's SARADC
      channel 1. U-Boot's download-key check reads channel 1 of a device named
      `saradc*`, and Flipper's is `adc@2ae00000`, so that check never fires.
      Channel 2 is the board's revision (U-Boot: 0-208 f0b0c1, 209-616
      f0b1c2). The RK3576's SARADC is not modelled yet.

86. **The RK3576's SARADC: the boot strap, BOOT1, the board's revision.**
    - **The ladder.** The docs' "Config Table for SARADC_VIN0_BOOT" (an image in
      the docs repository, read here) has eleven codes: 0, 416, 816, 1231, 1658,
      2048, 2437, 2862, 3279, 3680, 4095. They are exactly the MCU firmware's
      levels for BOOT1 (`saradc_id_pwm`), and the halfway points between them are
      U-Boot's revision ranges (0-208 f0b0c1, 209-616 f0b1c2). It is Rockchip's
      standard resistor ladder.
    - **What the channels read.** Channel 0 is SARADC_VIN0_BOOT: the board's
      divider gives UFS, then the microSD card, then USB (config 8, 2862, the
      order the docs give), and MASKROM_EN (BOOT0) grounds it (config 1, USB,
      the MaskROM). Channel 1 is BOOT1, the MCU's PWM on GPIO4 (12 bits, 2 kHz),
      filtered: its code is the duty, the firmware's levels being the codes
      (its pin is `cpu_adc_in1_boot`). Channel 2 is the revision: 0 for f0b0c1,
      416 for f0b1c2. The rest read 0.
    - **The model.** rk3576_saradc.c is the RK3588's second version, which the
      device tree falls back to. A single conversion through CONV_CON
      (hiword-masked), 20 µs. Then DATA, END_INT_ST (a 1 written clears it) and
      SPI 124 while END_INT_EN allows it: U-Boot polls, Linux takes the interrupt.
    - **What it gives.** U-Boot reads channel 2 and now sets `fdtfile` from the
      board's revision, as on the device (`adc single adc@2ae00000 0`: 2862,
      1.258 V). Flipper OS has the three in sysfs (`in_voltage0_raw` 2862,
      `in_voltage1_raw` 0, `in_voltage2_raw` 0). The MCU's `saradc set_id 6`
      makes channel 1 read 2047, `set_id 11` 4093: the PWM model's duty rounds a
      code or two off.
    - **What it does not.** U-Boot's download-key check reads channel 1 of a
      device named `saradc*`, and Flipper's is `adc@2ae00000`, so the default
      BOOT1 (0 V) does not send it to the MaskROM. Nothing reads BOOT1 yet (the
      docs: it "selects the OS boot source").
    - **Checked.** linux_check reads the three codes, then channel 1 again after
      the MCU's `saradc set_id 6`. The smoke test and linux_check's default and
      U-Boot modes pass.

87. **The Flipper OS installer runs.**
    - **What it is.** The docs install Flipper OS this way: the RK3576 in its
      MaskROM, `rockusb download-boot installer-falcon-loader.bin` from a
      computer, and the installer, a Linux of its own, installs to the UFS or the
      microSD card over Ethernet. The loader carries a FIT for U-Boot's SPL in
      Falcon mode, also published alone as `installer-falcon.itb`. It holds
      TF-A in three parts, the kernel (zstd, at 0x50000000), its ramdisk
      (0x5e000000) and a device tree per revision (0x5c000000), picked by
      `compatible` (`flipper,one-rev-REV`). The tree's `/chosen` has the ramdisk
      and the kernel's arguments, and SPL adds `/memory`.
    - **The machine as SPL in Falcon mode.** `falcon=FILE` (the launcher's `run
      --installer FIT`) does at the RK3576's start what log 75 does for U-Boot:
      the DDR blob's part, then the configuration for the board's revision. The
      kernel is decompressed (libzstd, a dependency QEMU has already), the
      ramdisk and the tree go in place, and the tree gets `/memory` after TF-A's
      2 MiB, as the direct boot has it. The kernel starts at EL2 with the tree's
      address in x0. TF-A's and OP-TEE's parts are left out; PSCI and SCMI are
      the machine's. An installer run needs no OS build: the microSD card is the
      device's own, or blank.
    - **What it does.** The kernel and its BusyBox userland come up in about
      30 s, with DHCP on both ports; with `--net` the first reaches the
      internet through passt. The interface comes up on the Flipper's screen
      ("FlipperOS Installation", "Device type: Flipper One rev. F0B0C1
      [flipper-one]") and as a TUI on the console. It finds the update server
      ("2 target(s), 430 build(s) found", nightly #158), the target (`/dev/sda
      [UFS] 59.6 GiB`, the emulated UFS), and the MCU's firmware (0.1.0, f1),
      which it would update after the system. Its menus answer the Flipper's
      buttons through the MCU.
    - **Where it stops.** "installation failed: /dev/sda is UFS but has no boot
      LU, so the boot ROM would have nothing to boot; reprovision the device
      first". The installer carries a scheme for the UFS (in its strings):
      - LU 0 "system", the rest of the capacity;
      - LU 1 and 2, "u-boot-a" and "u-boot-b": enhanced1, 16 MiB, boot LUs A and
        B, `bBootLunEn` picking one;
      - LU 3 "recovery": enhanced1, 128 MiB;
      - `bBootEnable` on, and WriteBooster if the device offers it.

      It reads and writes the Configuration Descriptor over `/dev/bsg/ufs-bsg`
      and offers "Reprovision UFS". QEMU's UFS has one LU and no boot LU, a
      read-only `bBootLunEn`, and a Configuration Descriptor it only answers
      reads of (patch 0015's).
    - **Next: provisioning.** LUs carved from the device's image by a written
      Configuration Descriptor, their unit descriptors (`bBootLunID`,
      `bMemoryType`), enhanced1 in the Geometry Descriptor, a writable
      `bBootLunEn`, and the boot W-LUN reading the enabled boot LU. Then a boot
      from the UFS: SPL from the boot LU.

88. **Flipper OS installed on the UFS by its installer, and booted from it.**
    - **The UFS provisioned (QEMU patch 0017).**
      - An LU takes how it was provisioned as properties (`boot-lun-id`,
        `memory-type`, `data-reliability`, `provisioning-type`), into its unit
        descriptor.
      - The device takes `boot-enable`, and a drive of its own (`nvram`) for
        `bBootLunEn`, which is now writable and kept across power cycles, as
        the device keeps it.
      - The geometry offers enhanced1, at no capacity cost.
      - The configuration descriptor is unlocked and answers what the LUs are
        (UFS 3.1's layout, four indexes). A write that asks for them as they are
        is taken; any other is refused.
    - **The installer's scheme.** The machine provisions the UFS as the
      installer would on its first install (a factory-fresh one, it does):
      - LU 0, the system's: what the 64 GB leave, in whole 4 MiB allocation
        units (15218);
      - LU 1 and 2: boot LUs A and B, 16 MiB, enhanced1;
      - LU 3: recovery, 128 MiB;
      - each LU its own image; `bBootEnable` on, A first.

      The installer: "ufs provisioning: ok … matches the Flipper scheme".
    - **The install** (with `--net`):
      1. the artifacts verified (sha256), then `blkdiscard` of the system LU and
         a GPT (loader, metadata, root);
      2. U-Boot to the inactive boot LU, B (32 KiB in), then `bBootLunEn`
         switched to B;
      3. the boot menu and recovery images;
      4. `mkfs.btrfs` and a `btrfs receive` of the Minimal profile (924 MiB, at
         about 0.6 MiB/s), and its kernels;
      5. the MCU's firmware (894.5 KiB) over I2C. It was staged, but after the
         installer's 180 s: "the update is still transferring after 180 s … the
         MCU keeps running 0.1.0". The emulated link's 4 KB/s is too slow for
         it, and that is the next thing to make faster.
    - **Booting it.** The machine plays the boot ROM now, in its order
      (SARADC_VIN0_BOOT: UFS, the microSD card, USB): a medium with Rockchip's
      RKNS image 32 KiB in, the UFS read through its enabled boot LU
      (`bBootLunEn`, from the device's own state), then SPL's FIT 8 MiB in.
      - An installer run (`--installer`) starts the installer once, as a
        download into the MaskROM is; a reset boots as the boot ROM does.
      - `run --uboot` without `--linux` boots the device's own storage.
      - The installed device: the boot ROM boots the UFS's boot LU B, and its
        U-Boot (the installed one, of Nov 25) finds the four LUs and LU 0's two
        boot entries, with its menu on the Flipper's screen. Flipper OS
        7.4.0-rc4 comes up to its login with its root on the UFS (`/dev/sda3`,
        btrfs, subvolume @Minimal), and `bBootLunEn` reads 2.
    - **On the way.** The installer's `blkdiscard` left the system LU's image
      fully allocated: QEMU zeroed it, in allocated-but-unwritten extents that
      `fallocate --dig-holes` passes over. The UFS's drives take `discard=unmap`
      and `detect-zeroes=unmap` now.
    - **Checked.** linux_check's UFS check is now the scheme's LUs, by LUN: their
      sectors, their boot LU ids, and `bBootLunEn`. Its U-Boot mode boots the
      microSD card past a blank boot LU. The smoke test passes.

89. **The MCU's I2C link at about its real speed.**
    - **Where the time went.** The installer's MCU update (log 88) needed some
      220 s for its 894.5 KiB, and linux_check's took 252 s. Counters in the
      rk3x model over linux_check's update, per 500 transfers (about 17 s): the
      MCU held SCL for 10 s of them, in some 750,000 tries of a held step, one
      every 2 µs. That polling kept QEMU's main loop waking 44,000 times a
      second, taking the global lock each time. The CPUs the transfer waits on
      (the MCU draining its 16-byte RX FIFO, Linux starting the next count)
      need the same lock for each register they touch. One FIFO took some 4 ms
      to drain.
    - **The slave says when it lets go.** On the bus, a master that a slave
      holds SCL on goes on the moment SCL is let go. Now the MCU's I2C slave
      says so (`rp2350_i2c_target_on_release()`): when a byte is read from its
      RX FIFO, one is written for a read, or its FIFOs are flushed or reset.
      The rk3x model then goes on with the held step at once
      (`rk_i2c_release()`, from the main loop). The 2 µs retry is now a
      fallback, after 100 µs.
    - **Result.** Some 9,000 holds per 500 transfers (one in a FIFO's worth),
      held about 1 s in all. linux_check's MCU update: 93 s, from 252 s. The
      MCU's log puts the transfer itself (erase done to image staged) at 39 s,
      some 11 ms per 256-byte block. On the device, a block takes some 6 ms on
      the bus at 400 kHz, and the driver then polls for RUNNING every 1 ms
      (the updater reports it only once the block is written): some 29 s in
      all. The rest of linux_check's 93 s is its own: sudo, and its look at
      the upload's status every 10 s. Most of the link's time now goes on
      Linux's side, between one count and the next.
    - **Checked.** The smoke test, linux_check and its MCU-update mode (94 s) pass.
    - **And in the installer** (a fresh install of release candidate 0.1.0-rc4,
      Minimal, on a new device's UFS): its MCU step stages 0.16.0 in 55 s, from
      erase done to image staged, inside its 180 s. The installer ends with
      "installation complete".

90. **The boot ROM's USB download: rockusb's download-boot, as the docs install
    Flipper OS.**
    - **What the docs do.** "How to install linux image": the board in its
      MaskROM (on the Flipper One, the MCU's Maskrom), `rockusb list`, and
      `rockusb download-boot installer-falcon-loader.bin`; the installer's
      interface comes up on the screen. The boot ROM's USB download
      (RK3576-Boot-ROM.md): USB0 a device, 2207:350e; vendor requests (0x40,
      0x0c) bring code, 0x471 for SRAM (the DDR blob, which returns to the boot
      ROM) and 0x472 for DRAM (SPL); 4096 bytes at most each, a shorter one
      ending the payload, a CRC-16 (CCITT) at its end, two zero bytes taken
      unchecked. rockusb and rkdeveloptool send it so; rkdeveloptool calls a
      device with bcdUSB's bit 0 clear "Maskrom".
    - **The model** (rk3576_maskrom.c). While the boot ROM waits there, from
      MASKROM_EN at the rail's start or with nothing to boot on the UFS's boot
      LU and the card (`run --uboot` on a new device), the cable reaches it
      through the USB mux, and the computer on the cable enumerates it: a
      Rockusb device in its MaskROM (bcdUSB 2.00, a vendor interface ff/06/05
      with a bulk endpoint each way, no strings). A payload that fails its CRC
      is dropped. One that passes runs, the machine's to say how. 0x471 code:
      the machine does the DDR blob's work (`rk3576_ddr_blob()`), and the boot
      ROM waits for more. 0x472 code: the boot ROM is left. The machine plays
      SPL in its Falcon mode on the FIT that the code carries after SPL's own
      (the installer's loader: 'ddr', 80 KiB; 'spl', 17.4 MiB, its FIT at
      0x31700 with its images), as `--installer` does from a file. Other 0x472
      code (rkdeveloptool's usbplug, SPL with U-Boot) it cannot run, and it
      says so.
    - **The computer's side.** The virtual PC's control transfers now go to
      4096 bytes. `scripts/fo_rockusb.py` speaks rockusb's `list` and
      `download-boot` over USB/IP from userspace: a loader's entries, the 0x471
      ones with their delays, then the 0x472 ones. It waits a moment for a
      refused import: after another client lets go, the computer takes the
      device back with a reset and enumerates it again first (some 120 ms).
      `usbip attach` gives the device to this PC's kernel for the real
      rockusb.
    - **Result.** `download-boot installer-falcon-loader.bin`: 'ddr' (CRC
      good) in 0.1 s, 'spl' in 13 s (its last two bytes zero: the docs'
      self-cancelling CRC, so the boot ROM skips its slow check). SPL in Falcon
      mode starts the installer's kernel. Its interface comes up on the
      Flipper's screen 30 s later, with the UFS (59.4 GiB) as its target, as
      `--installer` has it.
    - **Checked.** `linux_check.py --maskrom [--loader FILE]`: a blank
      device's boot ROM waits in its USB download; the computer enumerates it;
      `fo_rockusb.py list` finds a Rockusb device; 0x471 code with a wrong CRC
      is dropped, and with its CRC runs; then either the loader's download-boot
      brings up the installer, or 0x472 code with no FIT in it is refused.
      Stop, then the MCU's Maskrom (MASKROM_EN), puts it in its USB download
      again (once the CPU app has settled: Stop is its Power menu's). 62 s with
      the installer's loader, 11 s without. The smoke test, linux_check, its
      U-Boot mode (the boot ROM's choice of medium, split from SPL's part) and
      its MCU-update mode pass.

91. **Where an idle Flipper OS's time goes; the GIC's distributor writes.**
    - **Measured.** With Flipper OS at its login and nothing to do, QEMU used
      158 % of a host core: the eight RK3576 vCPUs 9-21 % each, the main loop
      22 %, the MCU's core 0 11 %. The MCU alone (plain `run`) idles at 15 %.
      Inside the guest, over 30 s: FlipCTL takes 12 % of a CPU and nothing else
      much. Per second: 381 arch-timer ticks (25 on each A53, 65-74 on each
      A72), 216 IPIs (169 of them function calls), 84 interrupts of the
      RK3576's timer (the broadcast, for the idle states that stop the local
      timer), 36 of the main bus's I2C, 13 of the SD card.
    - **The vCPUs' time**, from stack samples of QEMU's threads (eu-stack, 200
      rounds): an RK3576 vCPU was busy in 14 % of them. Of that busy time, 27 %
      was waiting for the BQL, 23 % TLB fills (page walks), 12 % MMIO, 11 %
      translation and TB lookups, 8 % helpers, and 8 % running translated
      code. `info jit` shows no TLB flushes in an idle 20 s, and gdb shows the
      kernel's TLBs small (128 or 256 entries) and little used. The misses are
      the guest's own work.
    - **The GIC (QEMU patch 0018).** A vCPU was in the GIC's update in one
      sample round of eight. A distributor write is done a byte at a time, and
      each byte ended with an update that looks at every interrupt (480) for
      every CPU (8), with the BQL held. A 32-bit write, as Linux masks and
      unmasks an interrupt with, made four. Now the bytes are written, then one
      update is made for the access; the interrupt lines come out the same. In
      the update: 13 sample rounds of 200, from 25. Idle: 151 % of a core, from
      158.
    - **What is left** is TCG's price for the guest's own housekeeping, spread
      over the BQL, the TLB, MMIO and translation; no one part of it is large.
      `--cpus 4` idles lighter, as before.
    - **And a check's flake.** linux_check's U-Boot mode once missed the boot
      entry after its reboot. U-Boot warns when its screen's redraw runs past
      its 50 ms budget ("cyclic function video_idle took too long: 56485us vs
      50000us max": here each frame goes through SPI0's FIFO a word at a time),
      and the warning can come in the middle of a line of its bootflow
      listing, an entry's among them. The check now takes it out before it
      reads the listing.
    - **Checked.** The smoke test, linux_check, its U-Boot and MaskROM modes
      pass.

92. **No BQL for an interrupt the CPU cannot take (QEMU patch 0019).**
    - **Counted.** A temporary count in cpu_exec's interrupt check, with
      Flipper OS booting and then idle. All CPUs together, the check took the
      BQL 14,000 to 64,000 times a second, and delivered 1,200 to 3,000
      interrupts. 12,000 to 43,000 times a second it found only an interrupt
      the CPU could not take as it was. A level interrupt stays requested
      while the guest masks it, and until the guest unmasked it, the check
      took the BQL and let it go at each pass of the vCPU's loop.
    - **The patch.** A target may say, from the CPU's own state alone and
      without the BQL, that none of the requested interrupts can be taken;
      then the check takes no BQL. An interrupt that comes meanwhile kicks the
      CPU, so the check is made again. Arm's A profile answers as
      arm_cpu_exec_interrupt() decides (the target EL from SCR and HCR, the
      masks in PSTATE), and leaves it to the BQL's path for anything it does
      not know or for FEAT_NMI's superpriority. The M profile's NVIC is the
      BQL's, so the MCU's cores are as before. EXITTB, HALT, RESET and DEBUG,
      and record and replay, still take the BQL's path.
    - **Result.** Idle: 122 % of a host core, from 151 (158 before log 91):
      the main loop 12 % (from 18-22), the MCU's core 0 7.5 % (from 11). Boot
      to login, one boot: 118 s (129 before). While Flipper OS boots, waiting
      for the BQL stays a quarter of a busy vCPU's time. By where, a third is
      in the vCPU thread's own loop (cpu_exec's returns: halts, kicks, queued
      work, the other CPUs' TLB flushes among it, which run under the BQL).
      About a fifth each is at the interrupt check (interrupts taken), at
      MMIO, and at the generic timer's registers.
    - **Checked.** The smoke test, linux_check (494 s, from 553 with log 91's
      patch and some 650 before it), its U-Boot mode (319 s), its MCU-update
      mode (the update over I2C in 63 s, from 94: the link waits less on the
      BQL too) and its MaskROM mode pass.

93. **The vCPUs' other trips: interrupts without an exit request, the TLB's
    dirty reset, the GIC in one pass (QEMU patches 0020-0022).**
    - **Interrupts without an exit request (0020).** A count of why cpu_exec
      returned, with Flipper OS booting: for an exit request 11,000 to 35,000
      times a second, all CPUs, half of them with no work queued for the
      vCPU. An interrupt that another thread raised (a timer's, a device's,
      another CPU's SGI) kicked the vCPU as a pause does, and each return
      meant the vCPU's thread took the BQL to look at its events. Under
      MTTCG an interrupt now wakes a halted vCPU and sends a running one to
      its interrupt check, as one it raises for itself did; a pause, queued
      work and exclusive sections still exit. Alone it moved the BQL's waits
      rather than shrank them (the BQL is busy: a waiter at one place waits at
      the next).
    - **The TLB's dirty reset (0021).** Each time a page of RAM gets its first
      TB, every vCPU's TLB is searched for entries to mark not dirty, and the
      search went through every mmu_idx (sixteen on Arm). A vCPU was in it in
      one stack sample round of ten while Flipper OS booted. Now only the
      mmu_idx that tlb_c.dirty says may have entries (a guest uses two or
      three): one round of 27.
    - **The GIC in one pass (0022).** With 0018's single update for a
      distributor write, the update itself was still the GIC's most frequent
      place in the samples: for each CPU, a pass over every interrupt (8 of
      480). An interrupt's state is kept per CPU as bit masks, so one pass
      gives each interrupt's candidate CPUs at once; the lowest numbered of a
      CPU's best priority still wins.
    - **Result.** Idle with eight cores: 67 and 82 % of a host core in two
      measurements (one more, 144 %, caught the guest at work), from 122 with
      0019 and 158 at log 91's start; boot to login 73-107 s, from some 129.
      linux_check 421 s (from 494 with 0019, some 650 before log 91), its
      U-Boot mode 261 s (from 319), its MCU-update mode 343 s with the update
      over I2C in 52 s (from 435 and 63), its MaskROM mode 53 s. With
      `--cpus 4`, one boot: login in 70 s, idle 112 %; four cores no longer
      clearly gain on eight.
    - **Checked.** The smoke test, linux_check, its U-Boot, MCU-update and
      MaskROM modes pass.

94. **The expanders' RESET filter at 20 ms.** One boot on four cores never
    started Linux. The RK3576 started at 76 ms and was off at 279 ms, and
    the MCU never powered it again: no "Host is powered" in its log.
    - **Why.** The MCU firmware's open-drain setup of the expanders' RESET
      pins drives them low for a few instructions (log 85), and the machine
      let a low pass if it lasted under 100 µs of virtual time. Those
      instructions are two writes to IO_BANK0, each needing the BQL. With the
      RK3576's cores booting from 76 ms on, the wait between them passed
      100 µs, and the main expander was reset, its rails with it.
    - **Fixed.** A low now resets the expanders once it has lasted 20 ms. The
      firmware's own resets hold it 50 ms.
    - **Checked.** Six boots, three with `--cpus 4` (82, 89, 94 s to the
      login) and three with eight (104, 111, 91 s), reached the login with
      the RK3576 never switched off. The smoke test passes.

95. **U-Boot's Rockusb on USB0: the device's storage from the PC, Rockusb's
    Loader mode.**
    - **What.** Flipper's U-Boot has `rockusb` (and `ums`). In its shell (`s` on
      the console at power-on), `rockusb 0 mmc 0` makes USB0 a Rockusb device
      in its Loader mode, through U-Boot's own DWC3 driver: what rkdeveloptool's
      or rockusb's `rl` and `wl` (read, write) speak, the card's sectors behind
      it. The computer on the cable enumerated it at once: 2207:350e
      "Rockchip" "USB download gadget". But not a command went through.
    - **Two things U-Boot's DWC3 driver wants that Linux's does not.** Both are
      the controller's, and the model had neither:
      - a bulk endpoint with no transfer gives XferNotReady when the host's
        token comes, if its DEPCFG asked for that. U-Boot's driver (older)
        starts a bulk transfer only on that event; Linux's starts one as its
        gadget queues a request, and does not ask. The model gave it for the
        control endpoint only.
      - a transfer whose last TRB (LST) is done ends, with XferComplete.
        U-Boot's driver makes a transfer for each request and waits for that
        event (XferInProgress, which the model gave, it passes over); Linux's
        sets LST on a stream's TRBs only, and keeps a transfer going.
    - **The PC's side.** `scripts/fo_rockusb.py` speaks the Loader mode over
      USB/IP: bulk-only transport, a 31-byte command block (USBC: Rockchip's
      command, a sector, a count), the data, a 13-byte status (USBS):
      `chip-info`, `flash-info`, `read START COUNT FILE`, `write START FILE`,
      `reset`. U-Boot's rockusb takes no flash-info (it answers at once with a
      status, and fo_rockusb.py says so), and its chip-info is zeros (the
      SoC's code gives it none).
    - **Result.** Eight sectors read in 1.2 s are the card image's; 64 KiB
      written far out on the card read back the same, and are in its image.
    - **Checked.** linux_check's U-Boot mode stops U-Boot at its shell first:
      its rockusb enumerates; sectors read are the card's; 64 KiB written read
      back the same and are in the card's image (then put back); `boot` goes
      on to the menu and Flipper OS (286 s, all of it). The smoke test,
      linux_check (Linux's gadget as before: NCM, MTP, its serial port) and
      the MaskROM mode pass.

96. **The boot's warnings, surveyed; a seed for the RNG, and why not one for
    KASLR.**
    - **What the kernel complains of** (Flipper OS booted directly, `dmesg`'s
      errors and warnings; no unit failed):
      - **The emulator's:** no GPU (panfrost's resets time out), no video
        decoder (rkvdec's warm-up times out), the GMAC's CSR clock without a
        rate ("clk_csr value out of range"), the DDR blob's word without a
        memory type ("devfreq-event: unsupported memory type 0x0"), the UFS
        device descriptor without bRefClkGatingWaitTime, and "KASLR disabled
        due to lack of seed".
      - **The device's own** (its tree, drivers or packages): the hubs'
        device links, UCSI (the MCU's PD service is a stub), the GMACs' delay
        properties, the watchdog's TOPs, the gauge's data memory, a
        world-writable unit file, an ALSA udev rule.
    - **A seed for the RNG.** On the device U-Boot gives the kernel seeds from
      the TRNG. Booted directly it had none. The machine now puts 32 bytes
      into /chosen's rng-seed (qemu_guest_getrandom: this PC's, or `-seed`'s):
      "random: crng init done" at 0 s.
    - **Not one for KASLR.** With a kaslr-seed too, KASLR forces KPTI on these
      cores, which have no E0PD ("kernel page table isolation forced ON by
      KASLR"). KPTI switches the ASID at every entry to the kernel and every
      return from it, and QEMU's TLB has no ASIDs, so each switch flushes it
      whole. Three boots to the login with the seed: 167, 174, 172 s; without
      it, 91-111 s. `run --uboot` has KASLR and KPTI, as the device does, and
      boots as slowly (some 190 s to the login in linux_check's U-Boot
      mode). An ASID-aware TLB in QEMU would make that cheap: open (PLAN).
    - **Checked.** Two boots with the RNG's seed alone: 99 and 116 s to the
      login, KASLR off as before. linux_check passes (443 s).

97. **A usbplug's Loader mode: the UFS and the card written from the PC, as
    rkdeveloptool and rockusb do it.**
    - **What.** Rockchip's own loader for the RK3576 (rkbin's
      RK3576MINIALL.ini: the DDR blob as 0x471 code, `rk3576_usbplug` as 0x472)
      is what rkdeveloptool's `db` and rockusb's download-boot send to a chip
      in its MaskROM, before `wl` or `write-file` writes an image to its
      storage. The usbplug starts USB0 again, as a Rockusb device in its
      Loader mode, the board's storage behind it. The machine took 0x472 code
      with a FIT only (the Flipper OS installer's SPL, in Falcon mode) and
      refused the rest.
    - **The usbplug.** rkbin's `rk3576_usbplug_v1.04.bin` is a Rockchip U-Boot
      with its device tree appended, not a FIT. So 0x472 code with no FIT is a
      usbplug now, and the machine plays it, as it plays the boot ROM and SPL
      (rk3576_maskrom.c):
      - The device leaves the bus for 100 ms and comes back with bcdUSB 2.01:
        its bit 0 tells rkdeveloptool and rockusb a Loader from a MaskROM.
      - Bulk-only transport on endpoint 1. It takes test unit ready, the
        flash's ID, flash info, chip info (`6753`, the RK3576's number
        backwards), the capabilities (direct LBA, a switch of storage), the
        storage got and switched, and sectors read, written and erased. Each
        command is laid out as rkdeveloptool's RKComm.cpp lays it out.
      - Behind it is the UFS's LU 0 (rockusb's storage 12), or the microSD
        card (2) after a switch.
      - The flash IDs are the usbplug's own names. Its table has only EMMC,
        NAND, SNAND, NOR, SATA, PCIE and UNKN, and its U-Boot sees the UFS as a
        SCSI disk, which it calls SATA, and the card as an MMC one, EMMC.
      - A command that fails gives its status at once, as Rockchip's code
        does. One whose data comes out from the PC has that data taken and
        dropped, so the PC's OUT transfer does not hang.
    - **Its reset** (Rockusb's 0xff, whatever its subcode) restarts the RK3576
      20 ms after the PC has the command's status. The boot ROM then boots the
      UFS or the card, or with neither (or with MASKROM_EN still held) waits in
      its MaskROM again.
      - Every restart of the RK3576 now takes the boot ROM off USB0 first, so
        a MaskROM restarted into its MaskROM comes back to the computer as a
        new device. Before, it stayed as it was (and here it would have stayed
        a Loader).
    - **fo_rockusb.py** gains rockusb's flash-id, capability, storage,
      switch-storage, download-sram and download-ddr (a file as 0x471 or 0x472
      code). It also takes a status where data should have been.
    - **Checked.** linux_check's MaskROM mode, with no `--loader`:
      - 0x472 code with no FIT: the device leaves the bus and comes back as a
        Loader (bcdUSB 2.01), with chip-info 6753.
      - The UFS's LU 0 is storage 12, with flash-info its 124,665,856 sectors
        (the launcher's view of it). 64 KiB written near its end read back the
        same and are in ufs.img; erased, they are zeros there and in the image;
        a read past the end fails.
      - The same on the card after switch-storage: 16,777,216 sectors, in
        sd.img.
      - The CLI's capability, storage and flash-id (SATA) give the same.
      - Reset: the RK3576 starts again, finds nothing to boot (the device is
        blank), and waits in its MaskROM, which the computer enumerates again
        (bcdUSB 2.00).
      - The MCU's Stop and Maskrom follow as before: PASS in 13 s.
      - 4 MiB went through it in 0.4 s written and 0.5 s read back (some
        10 MB/s, nearly all of it USB/IP's round trips).
      - The smoke test and linux_check (422 s) pass.

98. **The boot's three emulator warnings gone; `reboot maskrom`.**
    - **The DDR blob's word says LPDDR4X.** Linux's DFI (devfreq-event) read
      the DRAM's type from PMU1_GRF's OS_REG2 and found 0, DDR4's, which it
      does not take ("unsupported memory type 0x0"). The machine's word now
      says LPDDR4X: type 8, its low bits in OS_REG2 and its high one in
      OS_REG3, whose words are of the blob's version 3. The docs leave the
      Flipper One's kind open (LPDDR4 or 5), and rkbin's blob handles both;
      LPDDR4X is the commoner pairing on RK3576 boards.
      - U-Boot sizes DDR4 with a bank-group bit that the LPDDR kinds lack, so
        the geometry gains a row or column bit to keep 4 GiB. Its
        rockchip_sdram_size(), played over the new words, gives 1, 2 and
        4 GiB as before.
      - The direct boot skipped the blob, and so had no words at all. It
        now gets them too (rk3576_ddr_words()), but not the blob's ATAG,
        which is U-Boot's alone.
    - **The UFS says its bRefClkGatingWaitTime** (QEMU patch 0023). QEMU's
      UFS answered 0, and Linux complained at every boot ("Undefined ref clk
      gating wait time, use default 255us"). It now says 255 us, what Linux
      assumes when a device does not say.
    - **The GMACs' CSR clock.** stmmac sets its MDC divider from the rate of
      "stmmaceth", clk_gmac0_125m_src (and gmac1's), which is CPLL /
      (CLKSEL_CON(30) bits 14:10 + 1). The model's CRU starts at zeros, and
      the kernel's tree sets CPLL to 1 GHz, so the clock ran at 1 GHz, past
      stmmac's table ("clk_csr value out of range (0xffffff00 exceeds mask
      0x00000f00)"). Nothing in Linux sets those dividers; they now start at
      /8, 125 MHz as the clocks' names have it.
    - **`reboot maskrom`.** Flipper One's tree has a syscon-reboot-mode in
      PMU0_GRF at 0x40: mode-maskrom (BOOT_BROM_DOWNLOAD, 0xef08a53c), with
      mode-normal and boot-medium modes beside it. The model kept that GRF's
      words in halves, as a GRF's write mask has them, which would have
      mangled the word. Now that word is kept whole, through a reset of the
      SoC. At the reset the boot ROM takes BOOT_BROM_DOWNLOAD from it (and
      clears it): `reboot maskrom` in Flipper OS leaves the RK3576 in its
      MaskROM, USB0 a device for the computer on the cable.
      - The boot-medium modes (ufs, ufs-sd, emmc-sd ...) are not played: the
        boot ROM goes its usual way.
    - **Rockusb's reset as the usbplug does it.** Its subcode is now the
      board's to act on. 3 (rkdeveloptool's `rd 3`, rockusb's
      `reset-device maskrom`) writes BOOT_BROM_DOWNLOAD before the reset, as
      `reboot maskrom` does. 2 turns the RK3576 off, as TF-A's SYSTEM_OFF
      does. The others are a reset.
    - **Checked.**
      - A direct boot: none of the three warnings, and debugfs has both
        clk_gmac*_125m_src at 125 MHz. linux_check's log checks now fail if
        any of the three comes back.
      - `sudo systemctl reboot --reboot-argument=maskrom` (systemd 257 takes
        the argument only so): the RK3576 waits in its MaskROM.
      - linux_check's MaskROM mode writes Flipper OS's U-Boot (the kept
        card's first 12 MiB) to the blank card through the Loader mode, in
        0.9 s. `reset maskrom` then stays in the MaskROM despite the card;
        the usbplug again, and a plain reset boots the card's U-Boot, as the
        PC wrote it. PASS in 15 s.
      - linux_check's U-Boot mode: U-Boot still finds 4 GiB in the new
        words, and the mode now ends with the reboot into the MaskROM,
        which the computer enumerates. PASS in 535 s.
      - The smoke test (52 s) and linux_check (424 s) pass.

99. **The MT7921's Bluetooth: hci0 for Flipper OS, from its real firmware.**
    - **What.** The Flipper One's Wi-Fi and Bluetooth is a MediaTek MT7921
      (MT7961) on USB1, behind the board's hub (the tree: 0e8d:7961 on
      hub@2, its Bluetooth interface 0, its Wi-Fi interface 3). Flipper OS
      has the drivers (btusb with btmtk, mt7921u), the firmware
      (firmware-mediatek's BT_RAM_CODE_MT7961_1_2_hdr.bin) and BlueZ 5.82,
      whose service waited for an adapter that never came. Without one,
      BlueZ's mpris-proxy also held up some power-offs for 90 s.
    - **Its power.** Its PMU_EN is GPIO1_D5, which the tree's rfkill-gpio
      "Onboard WiFi+BT" drives (default-blocked; Flipper OS unblocks it at
      boot). The board pulls it down and puts the chip on USB while it is
      high: each power-up is a cold chip, its patch firmware gone. USB1's
      xHCI gains a second USB 2 port for it (QEMU's hub is full speed
      only): the first stays free for devices from the monitor.
    - **The chip** (mt7921.c), as MediaTek's USB Bluetooth is driven:
      - Descriptors: an interface association of three Bluetooth
        interfaces (e0/01/01): 0, HCI (interrupt 0x81 for events, bulk
        0x82 and 0x02 for ACL); 1, SCO (isochronous, the usual seven
        alternate settings); 2, ISO over interrupt (0x8a and 0x0a in its
        alternate setting 1), which btusb claims for MediaTek's chips.
      - Registers through vendor request 0x63: the chip's ID (0x7961 at
        0x70010200), its firmware's version and flavour (which name the
        file: _1_2); the "uhw" ones through requests 1 and 2.
      - WMT, MediaTek's commands to its firmware: HCI command 0xfc6f,
        answered by no Command Complete but an 0xe4 event that the host
        polls for with vendor request 1. The patch download (a query per
        section, which "not there yet" answers, then its data 250 bytes at a
        time), then "function on". The patch stays until power goes:
        each open's queries find it there, as HCI_QUIRK_NON_PERSISTENT_SETUP
        makes setup run at every open.
      - A Bluetooth 5.2 controller (HCI and LMP 0x0b, company 70, BR/EDR and
        LE) answering what its features and supported commands claim. That
        covers the HCI core's initialisation, BlueZ's settings, inquiry
        (complete after its length), LE scanning and advertising, and pages
        (Create Connection, a name request: their timeout), with MediaTek's
        BD_ADDR and ISO-setting vendor commands. No radio: nothing is
        found, nothing connects. A command it does not know is answered
        "unknown", and logged.
    - **What Linux says of it, its own.** btusb probes interface 2 too and
      finds no bulk endpoints ("failed to enumerate endpoints"). Then
      MediaTek's setup claims it for ISO. And the kernel lists its MediaTek
      quirks ("Enhanced Setup Synchronous Connection ... advertised, but
      not supported"). Some MT7921s' Bluetooth has no interface 2 at all
      (kernel bug 219333); this one's Wi-Fi is interface 3, so it has one.
    - **Checked.** In Flipper OS the chip is on USB from boot (it unblocks
      the rfkill):
      - btusb loads the firmware ("BT HW ver: 0x7961, SW ver: 0x008a"),
        hci0 comes up, and BlueZ's service starts with its controller
        (00:0C:E7:46:4F:01, manufacturer 70, version 0x0b) powered.
      - It goes discoverable and pairable; a scan starts and finds nothing.
      - Power off and on: setup runs again in 0.3 s, the patch still there.
      - rfkill blocked: the chip leaves USB. Unblocked: back, a cold chip,
        the whole download again (4.5 s), powered.
      - QEMU's log has nothing from the chip: no command, WMT op or register
        it did not know.
      - linux_check checks the chip, BlueZ's controller, a scan, and
        rfkill's block and unblock (466 s). Its U-Boot mode (528 s) and
        MaskROM mode, and the smoke test, pass.
    - **And a flaw of linux_check's.** Its U-Boot mode failed once, at the
      second boot's menu. U-Boot's query of the terminal's size (ESC 7, ESC
      [r, ESC [999;999H, ESC [6n ... ESC 8) wraps its "cyclic function
      video_idle took too long" warning. The warning was taken out of the
      listing, but the bare ESC 7 and ESC 8 stayed. When the warning landed
      inside the wanted entry's line, they stayed inside its file name too.
      Its log reader now strips those, and the rest of the terminal's
      escapes (CSI with intermediates, as agetty's ESC [!p; OSC).

100. **Flipper OS flashed through Rockusb: fo_rockusb.py's write-bmap.**
     - **What.** rockusb's write-bmap (bmaptool's way) writes only an image's
       mapped blocks, as its .bmap lists them, each range's SHA-256 checked.
       Flipper OS's builds come as an .img.zst with a .bmap. fo_rockusb.py's
       write read its whole file into memory, which a 6.4 GB image does not
       fit.
     - **Now** write takes its file 8 MiB at a time, a .zst one decompressed
       as it goes (Python's compression.zstd, standard since 3.14).
       write-bmap writes the mapped ranges, seeking forward through the image
       and decompressing on the way, and compares each range's SHA-256 with
       the bmap's.
     - **The whole flow, as a developer flashes a board:**
       - A blank device; in its MaskROM, the usbplug; switch-storage sd.
       - write-bmap of build 2501's debian-512-flipper-one-2501.img.zst: 4011
         of 6442 MB, in its 51 ranges, in 378 s (10.6 MB/s, mostly USB/IP's
         round trips).
       - reset: the boot ROM boots the card, then U-Boot's menu, the kernel,
         and Flipper OS's login, 3.5 minutes later.
     - **Checked.** linux_check's MaskROM mode fills the card with a marker,
       then write-bmaps a 4 MiB image with two mapped ranges onto it: the
       ranges are the image's, and the rest keeps the marker (16 s).

101. **The MT7921's Wi-Fi: wlan0 from its real firmware; scans find nothing.**
     - **What.** The MT7921's Wi-Fi is interface 3 of the same USB device,
       driven by mt7921u. Flipper OS has its firmware (firmware-mediatek's
       WIFI_MT7961_patch_mcu_1_2_hdr.bin and WIFI_RAM_CODE_MT7961_1.bin) and
       NetworkManager with wpa_supplicant. FlipCTL's Network menu has a Wi-Fi
       entry. The driver's protocol is mt76's, read from its source by a
       research pass into a device-side spec (endpoints, requests, registers,
       the MCU's framing, the command sequence, the scan).
     - **The chip's Wi-Fi** (mt7921.c):
       - Interface 3 (ff/ff/ff), its bulk endpoints in the order mt76 takes
         their roles from: IN 0x84 (frames, and the MCU's events once
         HOST_CONFIG bit 6 is set) and 0x85; OUT 0x08 (MCU commands), 0x04
         (the firmware's data while FW_DL_EN, then best effort), 0x05-0x07,
         0x09.
       - One register space, through the Wi-Fi's requests (0x63 and 0x66 of
         type 0xdf and 0x5f), the "uhw" ones and the Bluetooth's. Its ID and
         revision; CONN_ON_MISC's state (powered, then the RAM firmware
         running); the busy bits never set; WFSYS's init done. The WFSYS
         reset (a pulse on WF_SUBSYS_RST) puts the MCU back in its ROM. No
         request is ever stalled: mt7921u would take its bus for hung.
       - Its MCU: commands as mt76 frames them (a 4-byte length, the TXD,
         the MCU's header in its legacy, CE, EXT or UNI form), and events
         back on 0x84 (RXD0 of type 7 with the exact length, the command's
         seq echoed). The ROM's patch semaphore (2: download it), the patch
         and RAM regions' targets, patch finish, FW start. Its eids avoid
         the driver's unsolicited ones: patch finish's own 0x07 would be
         taken for a low-power event.
       - The NIC's capabilities: its MAC address (MediaTek's OUI, "FO", 2),
         two streams, HT, VHT and HE, 2.4 and 5 GHz. Then what bringing the
         interface up sends (MAC init, the RX path, device and BSS info),
         answered, and the waited register reads of the TX-power tables.
       - A scan (START_HW_SCAN) ends 1.5 s later with SCAN_DONE and no
         network found: no radio.
     - **Linux's side.** mt7921u's probe resets the whole USB device;
       btusb is rebound, and the Bluetooth's patch is still there. udev
       names the interface by its MAC (Debian's rule for USB network
       devices: wlx000ce7464f02), as on the device. NetworkManager manages
       it and scans it with a random MAC.
     - **Checked.**
       - `iw dev wlx000ce7464f02 scan` completes in 2.8 s with nothing found;
         the phy has both bands, their channels listed.
       - FlipCTL's Network > Wi-Fi: "Wi-Fi < ON >", and its visible networks:
         "No networks".
       - QEMU's log has nothing from the chip: no command or request it did
         not know.
       - linux_check: the Wi-Fi's firmware running, its interface
         NetworkManager's, a scan that completes and finds nothing, the
         Bluetooth as before, and rfkill's cycle with both (508 s).
       - Its U-Boot mode (522 s), MaskROM mode and the smoke test pass.

102. **An access point near the Flipper: its Wi-Fi finds it and joins it.**
     - **What.** With `run --wifi` the MT7921 model has an uplink (a `-nic`
       of model mt7921, passt as for the Ethernet port). With it, an open
       11g network is near: FlipperOneEmu, BSSID 02:0c:e7:46:4f:a0, on
       channel 6. The driver's side was read from mt76 and mac80211 first,
       into a second device-side spec (RX, TX, TX status, association).
     - **As the chip receives and sends frames** (mt7921.c):
       - Received frames go on IN 0x84 with an RXD of type 2, the channel,
         and RX group 3 (OFDM 6 Mbit/s, RCPI 0x82 on two chains: -42 dBm),
         the 802.11 frame at offset 32.
       - A scan that covers channel 6 gets the AP's beacon. mac80211 takes
         beacons into its BSS table whenever they come, unlike probe
         responses.
       - Frames the host sends come as a TXD and the frame at offset 68:
         802.11 for management frames, and for data before the station is
         authorized; 802.3 after.
       - Each frame that asks for its TX status (TXD5's TX_STATUS_HOST and
         PID) gets it, acked, echoing its WLAN index and PID. It goes before
         the AP's answer, which comes 30 ms later: mac80211 weighs them in
         that order.
       - The firmware's CNM asks for remain-on-channel before
         authentication and association. Each acquire is granted at once
         (an unsolicited UNI event, eid 0x27).
     - **The AP:** open authentication, then association (AID 1). It is
       legacy 11g, with no HT and no WMM: no block-ack sessions, non-QoS
       data. The station's data goes to the uplink as Ethernet frames, and
       the uplink's to the station as 802.11 data (FromDS, LLC/SNAP):
       unicast to it, multicast, broadcast.
     - **Checked.**
       - In Flipper OS, NetworkManager lists FlipperOneEmu (channel 6,
         signal 97, open). `nmcli dev wifi connect` joins it: authenticate,
         authenticated, associate, "RX AssocResp ... aid=1", associated,
         each on its first try.
       - DHCP from passt gives an address with the default route through
         the Wi-Fi; the gateway answers pings.
       - `iw link`: connected on 2437 MHz, -42 dBm.
       - QEMU's log has nothing from the chip.
       - linux_check adds `--wifi` where passt is installed: a scan finds the
         AP, and NetworkManager joins it (526 s). Its U-Boot mode (561 s),
         MaskROM mode and the smoke test pass.

103. **A WPA2 network beside the open one; FlipCTL joins them.**
     - **FlipCTL first.** With log 102's AP, FlipCTL's own Network > Wi-Fi >
       See visible networks lists FlipperOneEmu. Picking it shows a spinner,
       then the network's page: Disconnect, Forget this network, Auto join
       ON, Password open, DHCP, its IPv4 address.
     - **WPA2.** With a passphrase (`ap-psk`; the launcher's `--wifi`
       passes `--wifi-psk`'s, flipperone unless told) a second network is
       beside it: FlipperOneEmu-WPA2, the next BSSID, the Privacy bit, an
       RSN element (CCMP, PSK).
     - **The handshake is its AP's.** After the association, it sends
       EAPOL-Key message 1 (its ANonce). Message 2 brings the station's
       SNonce, and the AP derives the PTK: the PRF over the addresses and
       nonces, from the PMK. The PMK is PBKDF2-SHA1 of the passphrase,
       salted with the SSID. Message 2's MIC is checked against the KCK: a
       wrong one means a wrong passphrase, and a deauthentication (reason
       15). Message 3 carries the AP's RSN element and the GTK, wrapped
       with AES (RFC 3394) under the KEK. Message 4 ends it.
       - QEMU here has no gnutls, nettle or gcrypt. HMAC-SHA1 is glib's,
         and the AES is QEMU's own, as its TCG's AES instructions use.
     - **The keys go to the chip, which ciphers on the air.** On USB the
       frames stay clear. From the handshake's end, the AP's are marked as
       the chip decrypted them: RXD1's SEC_MODE is CCMP, with the Protected
       bit set. mt7921 then takes the IV and MIC as stripped, and mac80211
       needs no PN.
     - **Checked.**
       - Both networks are listed (WPA2, open). With the passphrase,
         NetworkManager joins the WPA2 one: DHCP, and the gateway answers.
       - A wrong passphrase: "Secrets were required", and the device is
         disconnected.
       - QEMU's log has nothing from the chip.
       - linux_check joins the open network, then the WPA2 one (423 s).
         Its U-Boot mode (460 s), MaskROM mode and the smoke test pass.

104. **An LE beacon near the Flipper; the Wi-Fi LED; the window's network.**
     - **The beacon.** BlueZ's scans found nothing, since there is no radio.
       Now, while the host scans, the MT7921's controller hears a beacon:
       - LE Advertising Reports of a non-connectable advertiser
         (ADV_NONCONN_IND);
       - a random static address, C0:FE:46:4F:42:01;
       - its flags and its name, "FlipperOneEmu Beacon";
       - −60 dBm.

       `bluetoothctl scan on` lists it. The LE features leave extended
       advertising out, so BlueZ scans with the legacy commands and reads
       the legacy reports.
     - **Its flags matter.** With flags 0x04 (no BR/EDR) alone, btmon showed
       the reports reaching the kernel and the kernel's Device Found
       reaching bluetoothd, which made no device of them. In a discovery
       without a filter, BlueZ takes an LE device only if its flags say
       general or limited discoverable. The beacon's flags are now 0x06.
     - **Duplicates.** Flipper OS keeps a passive LE scan running. Every scan
       it enables, passive or active, turns duplicate filtering off: the
       kernel does that while an advertisement monitor is registered. So
       the controller reports the beacon every second, as a real one would
       hear it. If the host filters duplicates, it reports once per scan.
     - When a discovery ends, BlueZ drops the device at once, because it is
       temporary and not connectable: `bluetoothctl devices` is empty
       afterwards.
     - **The Wi-Fi LED.** With `--wifi`, once NetworkManager joins the open
       network, Flipper OS lights the Wi-Fi LED (flipper-one:rgb:wifi). The
       panel link reports it (007e7c), through the MCU's WS2812 chain.
       FlipCTL has no Bluetooth screen: its Network menu ends at Ethernet.
     - **The window.** `gui --net --wifi` passes both options to its device
       (f349ffa).
     - **Checked.** linux_check's Bluetooth scan finds the beacon and
       nothing else. With `--wifi`, it checks that the Wi-Fi LED is off
       before the join and lit after it.
       - linux_check passes (523 s), as do its U-Boot mode (516 s), its
         MaskROM mode and the smoke test.
       - linux_check's reboot and power-off steps vary from run to run
         (27-45 s and 16-42 s across the last seven runs), with or without
         the beacon.

105. **KPTI's flips keep the TLB: a system call ten times quicker under
     U-Boot's KASLR.**
     - **The cost.** As log 96 found, KASLR forces KPTI on these cores, and
       U-Boot gives the kernel a seed for it, as on the device. KPTI flips
       TTBR1_EL1 at every entry to the kernel from EL0 and at every return:
       the kernel's tables with an mm's even ASID, the trampoline's with the
       odd one. QEMU's TLB has no ASIDs, so each change of the ASID flushed
       it whole, and the TB jump cache with it. That is twice for every
       system call and every interrupt from EL0. Through U-Boot, `dd bs=1`
       of 100 000 bytes (200 000 system calls) took 17-28 s: some 100 µs a
       call.
     - **Why a flip needs no flush.** Both ASIDs of a flip belong to the
       same mm:
       - TTBR0's mappings are the same under either.
       - The trampoline is mapped alike in the kernel's tables and its own.
       - Linux invalidates every change of a mapping with a TLBI, which QEMU
         applies for every ASID.
       - The kernel's mappings left in the TLB while EL0 runs are of no use
         to EL0, which may not access them.
     - **Patch 0024** (target/arm) adds a CPU property, `x-kpti-asid-pairs`,
       which the RK3576's cores set. With it, a write to TTBR1_EL1 keeps the
       TLB if it changes the ASID's bit 0 alone and the tables' address with
       it.
       - Without KPTI, an ASID and the next one may be two mms: Linux
         allocates ASIDs in pairs only with KPTI. But a switch between them
         leaves TTBR1's tables in place, so it still flushes.
       - So does every other change of the ASID: a context switch, EFI's
         runtime services.
     - **Measured** through U-Boot (KASLR and KPTI on, eight cores), the
       same probe before and after, and a direct boot (no KASLR, no KPTI)
       for reference:

       | | before | after | direct |
       |---|---|---|---|
       | `dd`, 200 000 system calls | 17.0-28.2 s | 1.5-2.1 s | 2.3-4.2 s |
       | launch to the login | 181, 197 s | 140 s | 105 s |
       | 300 fork-and-execs | 36-56 s | 32 s | 22 s |

       An exec is a new mm, so a new ASID and still a flush; and U-Boot
       comes before the kernel. Neither run had a fault in the kernel's
       log. Eight jobs copying and hashing 2 MB files never mismatched, and
       `xargs -P 8`'s results matched a sequential run's.
     - **Checked.** linux_check's U-Boot mode passes in 419 s (460 and
       516 s in the last two runs), its kernel reaching the login in 102 s
       (117, 138). The default mode (507 s), the MaskROM mode and the smoke
       test pass.

106. **Idle cores: the power-down idle state dropped; QEMU idles at a third
     of the host CPU.**
     - **Where this started.** In a direct boot, 300 fork-and-execs of
       `/bin/true` took 22 s (log 105's reference). ftrace's sched and ipi
       events over a loop of forks showed two things:
       - Children were placed on idle cores, and some were moved again by
         the stopper threads. To the guest the A53s are little; here they
         are as fast as the A72s.
       - Every hand-off to an idle core was slow. An IPI to an idle core
         took 1.26 ms (median; p90 7 ms), against 0.28 ms to a busy one.
     - **Not the host.** A thread on this PC wakes in about 70 µs (p99 about
       100 µs) after sleeping 20 ms. A small test program measured it, with
       a condition variable signalled.
     - **The idle state.** Split by the target core's idle state:

       | Target core | IPIs | Median |
       |---|---|---|
       | in WFI | 4 | 0.19 ms |
       | in cpu-sleep | 292 | 0.84 ms |

       The device's tree has one idle state, cpu-sleep: PSCI's power-down
       (0x10000), with its local timer stopped. Linux's way into it:
       - the CPU PM notifiers (the GIC's per-CPU state saved, the FP
         state);
       - the tick handed to the broadcast timer (the Rockchip timer: a
         global lock, MMIO);
       - the context saved, then PSCI's CPU_SUSPEND;
       - and the same way back.

       QEMU's PSCI does CPU_SUSPEND as a WFI and returns. Linux therefore
       takes each entry for a failed one: cpuidle counted 21,046
       "rejected" entries on core 0 after three minutes, each after the
       whole way in and out, for a WFI.
     - **Measured** in one boot, with the state then disabled through
       cpuidle's sysfs:
       - QEMU at idle: 159 % → 60 % of a host core.
       - An IPI: 0.83 → 0.21 ms (median), 1.68 → 0.46 ms (p90).
     - **The fix.** In a direct boot and in SPL's Falcon mode (the
       installer), where the machine plays the firmware, it marks the tree's
       `arm,idle-state` nodes disabled, as firmware does with a state it
       does not provide. Linux then registers no PSCI cpuidle driver and
       idles with WFI.
       - `run --deep-idle` (the machine's `deep-idle`) keeps the tree as it
         is.
       - U-Boot's tree (`run --uboot`) is U-Boot's to give, and keeps the
         state.
     - **Measured with the fix**, against `--deep-idle`:
       - QEMU at idle: 51 % of a host core, against 150 %.
       - IPIs: 0.22 ms, against 1.04 ms (median).
     - **Seen on the way**, the same slow wakes:
       - dw_mmc's newer driver arms a watchdog of about 11 ms for each
         command. It warns "Interrupt latency" when the completion is
         latched but not yet handled at expiry, because the core that the
         SD card's interrupt goes to woke slowly.
       - mt7921u reads its registers with USB control transfers, some 6 ms
         each: a chain of such wakes.
       - The guest's capacity-aware placement still moves tasks between
         cores for no gain (open).
     - **Checked.**
       - linux_check passes (493 s), with a new check that the cores idle
         with WFI.
       - Its U-Boot mode passes in 394 s, the login at 129 s. A first run
         failed: the launcher's new option had split an if/elif, so
         `--linux --uboot` gave U-Boot's drives twice.
       - The MaskROM mode and the smoke test pass.

107. **A sensor to connect to over Bluetooth LE; an empty transfer that lost
     data.**
     - **The sensor.** Beside the beacon, the MT7921's controller now hears a
       sensor near the Flipper: "FlipperOneEmu Sensor", C0:FE:46:4F:42:02.
       - It advertises as connectable (ADV_IND), with its flags, its Heart
         Rate and Battery services and its name. An active scan also gets a
         scan response from it.
       - LE Create Connection reaches it, by its address or from the accept
         list, and the controller becomes central. It answers the commands
         on a connection: Disconnect, Read Remote Version, LE Connection
         Update, LE Read Remote Features.
     - **ACL, L2CAP, ATT.**
       - ACL data goes both ways, over bulk 0x02 and 0x82. Each of the
         host's packets gets its Number of Completed Packets.
       - L2CAP PDUs are put together across ACL packets. Pairing is refused
         (SMP's "Pairing Not Supported"), and signalling requests are
         rejected.
       - An ATT server holds a GATT database:
         - Generic Access: name, appearance;
         - Generic Attribute: Service Changed;
         - Battery: 87 %, with notifications;
         - Heart Rate: a measurement each second once subscribed, and the
           body sensor location;
         - Device Information: maker and model.
     - **Linux waits for the enhanced event.** With LL privacy in the
       controller's features, Linux's LE Create Connection waits for LE
       Enhanced Connection Complete alone. It handled the legacy event
       ("Device Connected"), but its command waited out 20 s and cancelled.
       The controller now follows the host's LE event mask.
     - **An empty transfer took the first answer.** The first connection
       after a boot often never resolved its services. The host's MTU
       request reached the sensor, but no answer came back, and BlueZ gave
       up after ATT's 30 s. Debug lines showed the answer copied into an IN
       transfer of no length:
       - When Linux cancels a URB, its xHCI driver turns the transfer's
         TRBs into No-Ops.
       - QEMU's xHCI hands such a transfer to the device as an empty
         packet.
       - NAKed, it stayed first on its endpoint, and took the next packet
         queued there.

       Now an empty IN transfer completes empty, with nothing taken from a
       queue. The Wi-Fi's IN endpoints had the same flaw. An ACL packet too
       large for its transfer keeps its remainder for the next one.
     - **Checked.**
       - Six connections over two boots, each first one after a boot
         included, resolved their services in 1.3-3.5 s.
       - BlueZ shows the five services and the battery's 87 %. Heart rate
         notifications come each second (69, 70, 71).
       - linux_check's scan finds the beacon and the sensor. It connects to
         the sensor, finds its five services, reads its battery, and
         disconnects.
       - linux_check passes (502 s), as do its U-Boot mode (401 s), its
         MaskROM mode and the smoke test.

108. **FlipCTL's screens, one by one; the UFS as the Flipper One's.**
     - **The tour.** With `--net --wifi`, each of FlipCTL's screens opened
       from the menu.
       - Filled in as on a device:
         - Settings' System info: model, SoC, CPU serial, memory, MCU, OS,
           kernel, the SD card, the battery, the radios, every address;
         - Battery info;
         - LED Brightness: a group set to 80 % reached the MCU, and FlipCTL
           read it back;
         - Disk info;
         - OS Profiles: its five profiles, after about a minute of reading
           them and loading the highlighted one's kexec image;
         - Network: Wi-Fi, Ethernet (ETH0 at 1 Gb/s over DHCP), Routing info.
       - Apps and App Manager are empty: `/home/user/Apps` does not exist in
         the published image.
       - The UFS read as QEMU's: "UFS 4.1", "HS-G4 x2", and "-" for its life
         used and its health.
       - "USB-C1 power out" opened nothing. That is FlipCTL's (OS-04):
         - it reads Type-C port 0;
         - port 0 is the HD3SS3220's, USB-C2;
         - USB-C1's FUSB302, with the tree's three sets, is port 1;
         - the FUSB302 defers until the charger has registered its VBUS
           regulator, and the charger comes after the HD3SS3220 in the tree.
     - **The UFS (QEMU patch 0025).** QEMU's UFS takes what device it is as
       properties:
       - its version: wSpecVersion;
       - its link's highest HS gear, at both ends;
       - its health descriptor: pre-EOL info and both life-time estimates.

       The machine's is the Flipper One's:
       - UFS 2.2, by its specification, so HS-G3 at most;
       - new: normal, 0-10 % of its life used.

       Linux runs its link at HS-G3 x2 (rate B), with WriteBooster on (a 2.2
       device with the feature). FlipCTL shows "UFS 2.2", "HS-G3 x2", "0-10%"
       and "normal". Its name stays QEMU's, since the part is not published,
       and so does the host controller's version. U-Boot's "invalid UFS
       version 0x410" is about that register, UFSHCI 4.1, which its list of
       versions stops short of.
     - **The battery** is the tree's: 3100 mAh, not the 3000 assumed in log 29.
       Its node has two cells, 8.65 V to charge and 6.0 V empty.
     - **A check that raced Flipper OS.** linux_check's U-Boot mode picks its
       boot entry by file name, and looked for it with its boot counter,
       `+3-0`. Once Flipper OS has booted an entry well, the counter comes off
       the name. Boots through U-Boot are quicker now (log 105), so that
       happened before the check's reboot, and the menu after it had no such
       file. The check takes the name either way now.
     - **Checked.**
       - The Flipper OS installer, a dry run, still finds the UFS provisioned
         as its scheme has it ("Reprovision UFS… ok"), with the target ready.
       - linux_check passes (458 s), as do its U-Boot mode (386 s), its
         MaskROM mode (16 s) and the smoke test (51 s).

109. **The board's USB hub; the MT7921 at SuperSpeed behind it.**
     - **What the board has.** The device tree puts a hub on USB1, the
       host-only DWC3: `hub@1` (3431:6241) and `hub@2` (3431:6341), peers.
       That is a CoreChips SL6341, a USB 3.0 hub with four ports, which is
       two hubs to its host, as any USB 3 hub is. Linux's onboard hub
       driver knows both IDs, with a reset line and two supplies.
       - Its USB 2.0 hub is on USB1's USB 2 port, its SuperSpeed hub on the
         USB 3 one. Linux names a device on a root port by the xHCI's own
         port number ("raw"), and a DWC3 has its USB 2 port first: `hub@1`
         and `hub@2`.
       - Their ports: 1 the MT7921, under `hub@2` as `device@1`, so at
         SuperSpeed (the module is USB 3.0); 2 the USB-A connector, both
         halves; 3 USB-C2 (its SuperSpeed lanes through the HD3SS3220);
         4 nothing.

       Before this, the MT7921 sat on a second USB 2 port of USB1's
       xHCI, at high speed, and got no device-tree node.
     - **QEMU's xHCI (patch 0026, `dwc3-ports`).** QEMU numbers its USB 3
       ports first, and makes one USB port of each pair of a USB 2 and a USB
       3 port, so a USB 3 device and a USB 2 one cannot both be on a
       connection. With the property: the USB 2 ports first, in the
       Supported Protocol capabilities too, and each xHCI port its own
       QEMU USB port, "1" (USB 2) and "2" (USB 3) on each of the RK3576's
       controllers.
     - **The hub (`sl6341.c`).** One model, twice: the USB 2.0 hub (high
       speed, one transaction translator) on "1", the SuperSpeed hub on "2".
       Its ports do what Linux's hub driver asks: power, connection, reset;
       suspend on the USB 2.0 hub; on the SuperSpeed hub, link states
       (Rx.Detect, U0, U3), warm reset, U1 and U2 timeouts, the hub's depth.
       Only the ports wired to something take a device: QEMU's "1.2" and
       "1.3" (USB-A, USB-C2), "2.1" (the MT7921), "2.2" and "2.3". A device
       plugged in from QEMU's monitor with no port given goes to USB-A.
       Its identity past its IDs (no strings, bcdDevice 1.00, its delays) is
       not the chip's, which is not published.
     - **The MT7921 at SuperSpeed.** Its descriptors gain a USB 3.0 set
       (bcdUSB 3.20, 1024-byte bulk packets, the periodic endpoints'
       companions). It is on "2.1". Its wake lines to the host (GPIO1_C6 for
       Bluetooth, C7 for the Wi-Fi), which the tree's pins pull up, are held
       high.
     - **The tree's Wi-Fi interface node does not match.** The MT7921's node
       has the Bluetooth's `interface@0` (reg `<0 1>`: interface 0 of
       configuration 1) and `interface@0,3` with reg `<0 3>`, which Linux
       reads as interface 0 of configuration 3. The Wi-Fi is interface 3 of
       configuration 1, so it gets no node and no wake interrupt. mt7921u
       reads nothing from the tree, so nothing shows.
     - **What Linux makes of it.**
       - USB1's buses: `1-1`, a high-speed hub with 4 ports, and `2-1`, a
         SuperSpeed hub with 4 ports. Both have their device-tree nodes
         (`hub@1`, `hub@2`) and are bound to `onboard-usb-dev`.
       - The MT7921 is `2-1.1`, a SuperSpeed device, with node `device@1`;
         btusb's interface 0 has `interface@0`. btusb loads its firmware and
         mt7921u comes up as before (`wlx000ce7464f02`).
       - With `hub@2` now a device, fw_devlink says it cannot link it to the
         HD3SS3220 ("Failed to create device link (0x180) with supplier
         2-0047"): the tree's graph from the hub's port 3 to the mux. A device
         with the hub on it would say the same.
       - From QEMU's monitor:
         - a keyboard plugged in with no port given lands on USB-A (`1-1.2`),
           a tablet next on USB-C2 (`1-1.3`), both input devices;
         - the keyboard unplugged is gone (`USB disconnect`);
         - a USB stick at `2.2` is a SuperSpeed device on `2-1.2`, `sde`, and
           4 MiB written to it read back the same (35 and 42 MB/s).
     - **Checked.** linux_check checks the hub: both halves with their
       nodes, bound to the onboard hub driver, and the MT7921 behind the
       SuperSpeed one at 5 Gb/s. Bluetooth (its scans, the sensor's
       connection), the Wi-Fi (both networks), and rfkill's cycle, where the
       chip leaves the hub's port and comes back, pass as before.
       linux_check passes (491 s), as do its U-Boot mode (421 s), its MaskROM
       mode (16 s) and the smoke test (52 s).

110. **The access point is 802.11n.** It was an 11g one: 54 Mbit/s at most,
     and its frames came in at 6.
     - **Its elements.** Its beacons and association responses carry HT
       Capabilities, HT Operation and WMM's parameters:
       - two streams, 20 MHz, the short guard interval: MCS 0-15;
       - LDPC, STBC, A-MPDUs to 64 KiB;
       - on its channel, with nothing to protect.

       mac80211 makes an association HT only with WMM ("WMM/QoS not
       supported, disabling HT"), which is why the AP has it.
     - **Its rates.**
       - Unicast data to the station comes at MCS 15 with the short guard
         interval, 144.4 Mbit/s: P-RXV's word 0, HT mode.
       - Management frames, beacons and broadcasts stay at 6 Mbit/s, as an
         AP sends them.
       - A TX status for the station's data has MCS 15 too; for management,
         6 Mbit/s.
     - **Block Ack.** With HT, mt76 starts a Block Ack session for the
       station's traffic, and mac80211 sends the AP an ADDBA Request. The AP
       accepts it with an ADDBA Response: the same TID, immediate, a buffer
       of up to 64.
     - **Checked.**
       - `iw link` after a join: rx bitrate 144.4 MBit/s MCS 15 short GI,
         tx bitrate 130.0 MBit/s MCS 15. mt76 keeps the TX rate's guard
         interval as it last set it.
       - A temporary log line in the AP saw the station's ADDBA Requests
         for TID 0 and TID 7 as it joined, each answered with a buffer of 64,
         and none repeated.
       - linux_check's join now checks the rx bitrate. It passes (506 s), as
         do its U-Boot mode (392 s), its MaskROM mode (16 s) and the smoke
         test (49 s).

111. **Where a boot's time goes.** No change to the emulator here. This is a
     survey, for the next speed work.
     - **The vCPUs are mostly idle.** eu-stack sampled QEMU 210 times through
       a direct boot to the login. The RK3576's eight vCPUs were halted in 84 %
       of their samples, so about 1.3 of them were busy on average. QEMU's
       main thread was polling in 88 %, and the MCU's two cores were halted in
       87-98 % (FreeRTOS idles in WFI). Of the busy vCPU samples:
       - 60 % in the guest's code and helpers, about half of that waiting for
         the BQL, around interrupts and in the vCPU's loop;
       - 17 % waiting in an exclusive section. QEMU runs each inner-shareable
         TLB invalidate (Linux's TLBI ...IS, at every munmap, COW and exec) as
         safe work that stops every vCPU, the MCU's too;
       - 17 % translating code;
       - a few % each looking up TBs, walking page tables, flushing TLBs.
     - **The guest's view.** `systemd-analyze`: 28 s in the kernel and
       initramfs, 69 s in userspace. The critical chain waits 26.6 s for the
       root partition's device unit: the udev event for `mmcblk0p3` ends 8 s
       after coldplug has queued everything, behind the other events. Then
       NetworkManager, the USB gadget (7.8 s) and smbd (13.3 s).
     - **Not the SD card.** Measured inside one root shell: 1 MiB reads at
       48 MB/s, 4 KiB ones at about 2 ms each, and mmc's tracepoints give a
       request 0.25 ms from start to done (median) and 0.54 ms to the next.
       `blkid -p` of the root takes 0.23 s; one udev change event for it
       1.5 s.
     - **Starting a process is what is slow.** `/bin/true` takes 64 ms, `id`
       100 ms, `getent hosts` 230 ms, `sudo true` 0.7 to 2.2 s. A boot runs
       hundreds of processes, mostly one after another.
     - **A trap on the way.** Timing `sudo CMD` from outside counts sudo's own
       start: the first numbers had the SD card at 15 ms a read. Time inside
       one `sudo sh -c`.
     - **What could be done.**
       - Cheaper inner-shareable TLB flushes: wait only for each other vCPU
         to flush itself, not for all of them to stop at once. This needs
         care around QEMU's other exclusive sections, or it deadlocks.
       - Cheaper context switches: QEMU flushes its whole TLB at each change
         of ASID, the kernel's global entries too.
       - The BQL around interrupts.

112. **The guest's time 1.6 % fast; the generic timer at 24 MHz exactly.**
     - **Seen.** With `--net`, journald said "Time jumped backwards,
       rotating" every 32 s. systemd-timesyncd had synced once and logged
       nothing after. Measured from outside, the guest's uptime went 125.21 s
       in 123.20 s of the host's: a ratio of 1.0163.
     - **Why.** QEMU counts the generic timer a tick each whole number of ns,
       1e9 / CNTFRQ truncated. That makes a QEMUTimer's integer scale the
       exact inverse of the counter, so a timer never fires before its tick.
       At the RK3576's 24 MHz a tick is 41 ns, not 41.67, so the counter runs
       41.67 / 41 = 1.0163 times too fast, and so does the guest's clock.
       That is 0.52 s at each of timesyncd's 32 s polls, past its 0.4 s for a
       step, so it stepped the clock back every time (at debug level, which
       is why its log was quiet).
     - **QEMU patch 0027 (`x-exact-cntfrq`, set on the RK3576's cores).**
       - The counter is exact: `muldiv64(ns, CNTFRQ, 1e9)`.
       - A timer is armed in ns for the first ns at which the counter has
         reached its tick, rounded up. The counter there is never short of
         it, which was all the truncation was for.
     - **QEMU's WFxT timer took ticks as ns.** WFIT, WFET and WFE armed it
       (`timer_new_ns`) with an absolute tick count. A tick count read as ns
       is long past, so the timer fired at once. Linux on the A53 and A72
       has no WFxT, and its WFE waits come after an LDXR, where QEMU's WFE
       returns at once anyway; so little changes for it. They convert now too.
     - **Checked.** The guest's uptime goes 123.37 s in 123.39 s of the
       host's. No time jump in 300 s with NTP. The Rockchip timer (TIMER0)
       already converted with `muldiv64`. linux_check now times the guest's
       uptime against the host's between its first console and its reboot,
       about 170 s, and wants it within 0.4 % (plus how long its two readings
       took). It passes (471 s), as do its U-Boot mode (407 s), its MaskROM
       mode (16 s) and the smoke test (49 s).

113. **The UART between the chips; Flipper OS's console there names no
     port.**
     - **The line.** The RK3576's UART4 (the tree's "MCU interconnect") and
       the RP2350's UART0 (GPIO32 and 33, its firmware's "uart: cpu") are
       wired to each other now (`uart_link.c`). Before, UART4 went to a
       socket, and UART0 to nothing.
       - The link is two chardevs, one at each end. What one end's UART sends
         goes into the other's receiver as fast as its FIFO takes it (64 KiB
         wait at most).
       - Speed is not modelled: bytes cross whatever each end's baud rate.
       - `linux4.sock` (the launcher's `console --uart4`) now watches UART4's
         end: it gets a copy of what UART4 sends, and what it types goes to
         UART4 beside the MCU's bytes.
       - The SoCs take their UARTs' chardevs from the board when it gives
         them.
     - **The MCU's end.** Its CLI's `uart_echo start` opens UART0 at 230400
       and sends back what it receives. Linux's string came back from the
       MCU, and its log said "[UartEcho] Transmit complete".
     - **Linux's end is ttyS1 (OS-05).** Flipper OS's command line has
       `console=ttyS4`, and the tree's alias for UART4 is `serial4`. But the
       kernel makes four 8250 ports at boot (`CONFIG_SERIAL_8250_RUNTIME_UARTS=4`),
       so line 4 does not exist and UART4 takes the first free one, ttyS1.
       `/proc/consoles` has ttyS0 and tty1 only: the kernel's messages never
       go to the MCU, and no getty runs there. A test's `printf ... >
       /dev/ttyS4` made a regular file in /dev.
     - **Checked.** linux_check starts the MCU's `uart_echo` from its CLI,
       sends a string on ttyS1, reads it back from the MCU, and finds it in
       `linux4.sock` too. It passes (547 s), as do its U-Boot mode (399 s),
       its MaskROM mode (16 s) and the smoke test (49 s), where the MCU's
       UART0 is on the line with the RK3576 off.

114. **A Bluetooth speaker near the Flipper: an inquiry finds it, SSP pairs
     with it.** Until now the MT7921's controller found nothing over BR/EDR,
     and its pages timed out.
     - **Found.** "FlipperOneEmu Speaker", C0:FE:46:4F:42:03.
       - An inquiry reports it 0.3 s in, as the host's inquiry mode asks.
         Flipper OS asks for extended results: its name and its services'
         UUIDs (A2DP's sink, AVRCP), class 0x240414 (a loudspeaker; rendering,
         audio), -50 dBm.
       - A name request answers its name.
       - A page connects (handle 0x0041). It answers on that connection:
         - remote features, both pages (SSP on the host's, no Secure
           Connections);
         - version, clock offset, RSSI, sniff and back, link policy,
           supervision timeout, packet type, role.
     - **Paired, SSP's Just Works.**
       - Authentication Requested; Link Key Request; the host has none;
         IO capabilities: the speaker's NoInputNoOutput, general bonding, no
         MITM.
       - User Confirmation, which Linux's kernel accepts itself: no agent is
         asked.
       - Simple Pairing Complete, a link key (unauthenticated, P-192),
         Authentication Complete, then encryption on (key size 16).
       - Later, a link key the host offers is one the speaker remembers,
         whichever it is.
     - **L2CAP and SDP** on its connection.
       - Signalling: information (extended features, fixed channels),
         connection, configuration both ways, echo, disconnection.
       - SDP on PSM 1, with one record, an A2DP sink: its class, L2CAP and
         AVDTP 1.3, the public browse group, A2DP 1.3, "Audio Sink", a
         speaker's features.
       - Its other channels are refused. A `connect` reaches the speaker,
         but BlueZ's A2DP channel is refused ("br-connection-refused"):
         audio is not modelled.
     - **What BlueZ makes of it.** `bluetoothctl pair`: "Pairing
       successful"; Paired and Bonded yes, LegacyPairing no; UUIDs Audio Sink
       and A/V Remote Control; the audio-card icon. btmon shows the exchange
       as above, two SDP searches answered (the record, then none for the
       next).
     - **Checked.** linux_check's scan now wants the speaker beside the beacon
       and the sensor. It pairs with it (SSP, "LegacyPairing: no", the Audio
       Sink found by SDP) and removes it again. linux_check passes (491 s),
       as do its U-Boot mode (443 s), its MaskROM mode (17 s) and the smoke
       test (51 s).

115. **The speaker plays: A2DP.** Log 114's speaker refused AVDTP's channel,
     so BlueZ's `connect` ended in "br-connection-refused". It now takes
     AVDTP and plays what PipeWire sends it to a file.
     - **AVDTP 1.3** on PSM 25: its signalling channel, then the media
       channel, the second connection on that PSM (after OPEN).
       - One stream end point: SEID 1, an audio sink, SBC. It takes every
         rate, channel mode, block length, subband count and allocation,
         and bitpools 2 to 53.
       - It accepts DISCOVER, GET_CAPABILITIES and GET_ALL_CAPABILITIES,
         SET_CONFIGURATION (the configuration is kept for
         GET_CONFIGURATION), OPEN, START, SUSPEND, CLOSE, ABORT, RECONFIGURE
         and DELAYREPORT. Anything else gets a general reject.
     - **Its media.** Each packet is RTP (version 2; its CSRCs and any
       extension are skipped), SBC's payload header, then SBC frames.
       - The frames go, as they come, to the file the `speaker` property
         names (`run --speaker FILE.sbc`): raw SBC, which `ffmpeg -f sbc`
         decodes.
       - Without a file, the frames are dropped.
     - **L2CAP.**
       - The speaker's MTU is now 1000, and an L2CAP PDU of up to 2 KiB is
         reassembled.
       - A second channel on SDP's or AVDTP's PSM while it has one open is
         refused (no resources).
       - Other PSMs (AVRCP's AVCTP) are still refused (PSM not supported).
     - **What Flipper OS makes of it.**
       - `bluetoothctl connect`: "Connection successful".
       - WirePlumber adds a sink, "FlipperOneEmu Speaker" [bluez5]
         (`bluez_output.C0_FE_46_4F_42_03.1`), as the default, volume 0.40.
       - PipeWire chooses SBC at 48 kHz: joint stereo, 16 blocks, 8
         subbands, loudness, bitpool 53 (the speaker's most), 357 kbit/s.
       - `pw-play` of a 440 Hz tone for 3 s: the file decodes to 48 kHz
         stereo, the tone at 439.9 Hz for 2.91 s, peak to RMS 1.42 (a sine's
         is 1.41).
       - The tone is at −33 dBFS (played at −6): PipeWire turns it down
         itself (the sink's 0.40), since the speaker has no AVRCP for its
         volume. That is the USB bullet's open item in PLAN.
     - **Checked.** linux_check pairs with the speaker, connects, plays the
       tone with `pw-play` to PipeWire's Bluetooth sink, and decodes the
       speaker's file (`sbc_tone`: ffmpeg, the loudest stretch's zero
       crossings): 440 ± 5 Hz for more than 2.5 s. It then disconnects and
       removes the speaker. linux_check passes (520 s), as do its U-Boot
       mode (416 s), its MaskROM mode (16 s) and the smoke test (46 s).

116. **Wi-Fi on 5 GHz: an 802.11ax network on 80 MHz.** The access point's
     two networks were both on 2.4 GHz, 802.11n, although the MT7921's
     capabilities already told the driver of 5 GHz, VHT and HE (two streams,
     80 MHz).
     - **FlipperOneEmu-5G.** It is open, on channel 36 (`ap-channel-5g`: 36
       to 48 or 149 to 161, 80 MHz without DFS). Its BSSID is the one after
       the WPA2 network's.
       - Its beacon is as hostapd's on 5 GHz:
         - OFDM rates only (6, 12 and 24 basic), and no DS parameters or ERP;
         - HT capabilities with 40 MHz, and its HT operation (the secondary
           channel the other of its pair);
         - VHT capabilities and operation (80 MHz, centre channel 42);
         - HE capabilities (40 and 80 MHz on 5 GHz, LDPC, HE-MCS 0-11 on two
           streams) and operation (BSS colour 1, HE-MCS 0-7 basic);
         - WMM.
       - Its association response has the same elements, as mac80211 wants.
       - Its data comes at HE-MCS 11 on two streams, 80 MHz, the 0.8 µs guard
         interval (P-RXV: mode 8, frame mode 2, LDPC). The TX statuses of the
         station's data say the same (TXS0's bandwidth: 80 MHz).
     - **Each network on its own channel.**
       - A frame of the AP's carries its network's channel in its RXD, taken
         from its addr2.
       - A scan finds the networks whose channel (band and number) it takes
         in.
       - A TX status's rate follows the network its frame is for.
       - Realize now checks `ap-channel` too (1 to 13).
     - **What Flipper OS makes of it.**
       - Its regulatory domain is the world's (country 00). 5180 MHz is
         allowed with HT40+ and VHT80, and its No IR goes once the beacon is
         heard.
       - `iw dev scan` finds three BSSs, FlipperOneEmu-5G at 5180 MHz.
       - `nmcli dev wifi connect FlipperOneEmu-5G` authenticates and
         associates (capability 0x1), and DHCP gives an address. The gateway
         answers.
       - `iw dev link`: freq 5180.0, "rx bitrate: 1200.9 MBit/s 80MHz HE-MCS
         11 HE-NSS 2 HE-GI 0 HE-DCM 0", and the same for tx. mac80211
         downgraded nothing.
     - **Seen on the way.** dw_mmc's watchdog warned "Interrupt latency" three
       times around the login, at 78 s. A command's interrupt was latched but
       not yet handled when the 10 ms of its watch ran out, and each command
       completed. This is the emulator's interrupt latency under load, for
       the speed work.
     - **Checked.** linux_check's scan now wants three networks, two on
       2.4 GHz and one on 5 GHz. After the open and WPA2 networks it joins
       FlipperOneEmu-5G: an address, the gateway answering, freq 5180, and
       HE-MCS 11 at 80 MHz both ways. linux_check passes (481 s), as do its
       U-Boot mode (403 s), its MaskROM mode (16 s) and the smoke test
       (50 s).

117. **Broadcast TLB flushes without stopping every CPU (QEMU patch 0028).**
     Log 111's survey left exclusive sections at 17 % of the busy vCPUs'
     time.
     - **What a process start cost.** With eight vCPUs, once the boot had
       settled, `/bin/true` took 63-125 ms, `sh -c true` 80-103 ms and `id`
       89-150 ms. With one vCPU (`--cpus 1`) each took 45-56 ms: eight CPUs
       were slower than one.
     - **Counted.** A throwaway patch of counters was read with gdb.
       - Every exclusive section was a synced TLB flush, one each.
       - There were some 290 for each process a shell starts, and several
         hundred a second with the guest idle.
       - Each kept its source waiting 48 µs on average.
     - **Why so many.** Linux calls `flush_tlb_page` (a TLBI VALE1IS, then a
       DSB) at each copy-on-write fault and at each write that makes a
       read-only PTE writable. After a fork, each page the shell writes
       takes one.
       - It is one TLBI for each DSB, so syncing at the DSB instead would
         not help.
       - Nor would hardware dirty-bit management (ARMv8.1's HAFDBS, which
         the cores lack): a page shared for copy-on-write is read-only in
         earnest.
     - **What a flush cost.** QEMU ran each as an exclusive section:
       - the source left cpu_exec;
       - every other vCPU was kicked out of its own, and the halted ones
         woken, each taking the BQL to process its work (the MCU's two cores
         too);
       - and all of them waited for the source.

       Skipping the sync altogether (unsafe, for the measurement only) cut
       the times in half: `/bin/true` 27 ms.
     - **The patch.**
       - The source flushes itself and posts the flush to each other CPU on
         its memory. The MCU's cores, on another memory root, are left
         alone.
       - It waits only for the CPUs running guest code. They break out of
         their TB chains and do the flush between two TBs
         (cpu_handle_interrupt), without leaving cpu_exec or taking the
         BQL.
       - A CPU not running guest code does it before it next runs some
         (tcg_cpu_exec, cpu_exec_step_atomic). It is neither woken nor
         waited for.
       - While the source waits, it does what is asked of itself, so two
         sources never wait for each other.
       - A CPU that does not answer within 50 µs (blocked for the BQL, its
         thread not scheduled) makes the source fall back to the exclusive
         section.
       - Each CPU queues 16 requests. Past that, the rest becomes a whole
         flush of their mmu_idxes.
     - **What it gives.** Measured two minutes after a boot, against the
       settled times above:
       - `/bin/true` takes 23-26 ms (63-125 before);
       - `id` 43 ms (89-150);
       - `sh -c true` 29-38 ms (80-103);
       - `getent hosts` 35-39 ms (100-157).

       That is 2.5 to 4 times quicker, and quicker than skipping the sync
       had been.
     - **Is it right.**
       - stress-ng's tlb-shootdown (eight workers), vm with `--verify` and
         fork, mmap with `--verify` and fork, and memthrash with `--verify`
         all passed, and none failed.
       - Three `xz -T8` round trips of a 23 MB file, run while two loops
         forked, and a parallel sort each gave the same sha256.
       - dmesg shows nothing.
     - **Checked.** A whole run of linux_check is quicker too.
       - Its default mode passes in 447 s (481-520 before), the login at
         76.5 s.
       - Its U-Boot mode passes in 293 s (403-435), the login 102 s after
         U-Boot starts the kernel.
       - Its MaskROM mode passes in 16 s and the smoke test in 47 s.
       - Its first run on the patch caught a flaw in its own Wi-Fi check:
         `iw dev scan` found the chip busy with NetworkManager's scan, so it
         tried again, but the failed try's error stayed in the output. Its
         error is now not shown.
       - README's boot times are now about a minute and a quarter, and two
         minutes through U-Boot.

118. **WPA3-Personal: SAE and protected management frames.** This was the
     Wi-Fi bullet's last open item.
     - **FlipperOneEmu-WPA3.** It is beside the 5 GHz network (channel 36,
       802.11ax), its BSSID the next one, with the WPA2 network's passphrase
       (`--wifi-psk`). Its RSN element: CCMP, AKM 8 (SAE), MFP required and
       capable (0x00c0), BIP-CMAC-128 for group management frames.
     - **SAE (sae.c).**
       - Group 19: P-256 in Montgomery form on 64-bit limbs, its points
         Jacobian.
       - The PWE by hunting and pecking: the first x that is on the curve,
         y's parity that of the seed.
       - The commit: a scalar (rand + mask) and the inverse of mask times the
         PWE.
       - From the peer's commit, K = rand (peer scalar × PWE + peer
         element). The KCK and the PMK come from KDF-SHA256-512, and the
         confirms are HMAC-SHA256.
       - It was checked on the host against a textbook Python
         implementation (affine points, Python's integers): the PWE, both
         commits, the KCK, the PMK, the PMKID and the AP's confirm, all
         equal on 21 cases (random scalars and passwords).
     - **The exchange.**
       - The station's commit is answered with the AP's, and its confirm,
         once checked, with the AP's. The station is then authenticated.
       - Another group gets status 77, a wrong confirm (the passphrase
         wrong) status 15, and open authentication status 13.
     - **Its handshake, AKM 8's.**
       - The PMK is SAE's, and the PTK comes from KDF-SHA256 (384 bits).
       - The MICs are AES-128-CMAC (in mt7921.c beside the key wrap), with
         key descriptor version 0.
       - Message 3 has WPA3's RSN element, the GTK and the IGTK (key 4, IPN
         0), padded and wrapped.
     - **Protected management frames.** The station's ADDBA Request may
       carry room for CCMP's header. The AP's ADDBA Response has the
       Protected bit and comes as the chip decrypted it.
     - **What Flipper OS makes of it.**
       - `iw dev scan` finds four BSSs. FlipperOneEmu-WPA3 shows
         "Authentication suites: SAE" and "MFP-required MFP-capable
         (0x00c0)".
       - `nmcli dev wifi connect FlipperOneEmu-WPA3 password flipperone`
         activates it. dmesg shows two authentications (the commit, then the
         confirm), then the association (capability 0x11).
       - The connection's key-mgmt is sae, and `iw dev station dump` shows
         it authorized, MFP yes. Its rate is HE-MCS 11 both ways, and the
         gateway answers.
       - mac80211's tracepoints show both Block Ack sessions (TIDs 0 and 7)
         start and turn operational (TX_START, then TX_OPERATIONAL with a
         buffer of 64), so the protected ADDBA Response was taken.
       - A wrong passphrase: "denied authentication (status 15)", and
         NetworkManager gives up.
     - **Checked.**
       - linux_check's scan now wants four networks, two on 2.4 GHz and two
         on 5 GHz.
       - It joins FlipperOneEmu-WPA3: an address, the gateway answering, MFP
         yes, key-mgmt sae.
       - Then a wrong passphrase must fail with SAE's confirm refused.
       - linux_check passes (370 s, the login at 61.9 s), as do its U-Boot
         mode (240 s), its MaskROM mode (17 s) and the smoke test (44 s).
       - The Wi-Fi bullet in PLAN is now done.

119. **Exceptions and interrupts without the BQL (QEMU patch 0029); a
     context switch measured.**
     - **After patch 0028.** A boot was profiled (eu-stack, 100 s from the
       kernel's start). Of the busy vCPU samples, 32 % waited for the BQL in
       cpu_exec_loop:
       - 29 samples where it takes an interrupt (cpu_handle_interrupt);
       - 25 where it takes an exception (cpu_handle_exception: every system
         call and every abort).

       Their return addresses tell the two apart. bql_lock_impl tail-calls
       the mutex, so its own frame is not in the stacks.
     - **What the BQL guarded there: nothing, for these.**
       - Arm's do_interrupt, for an SVC, an abort, an undefined instruction
         or a physical IRQ or FIQ, changes the CPU's own registers.
       - Its EL change hooks are the PMU's, which do nothing while no
         counter is enabled (patch 0013's test).
       - The GIC-400's state is not touched: the guest acknowledges an
         interrupt through MMIO.
       - do_interrupt then sets EXITTB, and the next check took the BQL
         again just to clear it.
     - **The patch.**
       - A target may say that an exception (do_interrupt_unlocked) or an
         interrupt (cpu_exec_interrupt_unlocked) needs no BQL, and cpu_exec
         then takes none.
       - EXITTB alone is cleared atomically.
       - Arm's A profile says so on a CPU without a GICv3 CPU interface,
         with its hooks idle: for UDEF, SVC, prefetch and data aborts, IRQ
         and FIQ.
       - PSCI's HVC and SMC, semihosting and debug keep the BQL. So do the
         M profile, record and replay, and single-stepping.
     - **What it gives.**
       - In the same profile the BQL waits in cpu_exec_loop went from 54
         samples to 2, and the busy samples from 168 to 79 (of some 1,700):
         the vCPUs do a boot's work in half the busy time.
       - The boot itself is no quicker (FlipCTL's first frame at about 70
         s), and neither is a process start (`/bin/true` 23-24 ms). What is
         left waits elsewhere.
     - **A context switch, measured.**
       - A pipe ping-pong between two processes takes 865 µs a round trip on
         one core and 959-1,099 µs between two; the write and read without a
         switch take 26 µs.
       - `/bin/true` pinned to one core takes 14 ms, and unpinned 31-33 ms.
       - QEMU flushes its whole TLB and the TB jump cache at each change of
         ASID, which Linux makes at each switch between processes.
       - A throwaway patch kept the kernel's entries (those above 2^48),
         which is right for Linux without KPTI, whose kernel mappings are
         global. The ping-pong took 464 µs on one core and 307 µs between
         two.
       - But `/bin/true` was no quicker (28-29 ms), and nor was the boot. It
         was not kept. An exact version would need the TLB to keep each
         entry's nG.
     - **Checked.**
       - stress-ng's tlb-shootdown, vm, mmap and memthrash stressors (with
         `--verify`) pass, as with patch 0028. So do the xz and sort round
         trips, and dmesg shows nothing.
       - linux_check passes (461 s, the login at 77.5 s), as do its U-Boot
         mode (267 s, the login at 93.8 s), its MaskROM mode (17 s) and the
         smoke test (49 s). Its times vary run to run (370-461 s on much the
         same code).
       - PLAN's milestones M1, M2 and M5 still said not started. They are
         now marked as under way.

120. **Where a boot's time goes now; FlipCTL's networks and its modem
     page.** No change to the emulator. These are notes for what comes next.
     - **systemd-analyze, a direct boot on patches 0028 and 0029.** 19.6 s in
       the kernel and 53.2 s in userspace: 72.8 s (log 111: 28 + 69 = 97 s).
       multi-user.target is reached 48.7 s into userspace.
       - The critical chain waits 11.2 s for the root partition's device
         unit (26.6 s in log 111), the udev event for mmcblk0p3 behind the
         others of the coldplug.
       - Then sysinit, the USB gadget (5.1 s), NetworkManager (3.4 s), and
         smbd (17.0 s). Of smbd's 17 s, 15.5 pass before smbd's own main():
         its ExecStartPre's, `update-apparmor-samba-profile` (a shell script
         that reads smb.conf) and `nft`. That is Flipper OS's own work,
         slow under TCG.
       - The profile (log 119) has the vCPUs halted 95 % of the boot, so
         the boot is now bound by latency, not by the vCPUs.
     - **The SD card.** 4 KiB direct reads take 2.4-2.7 ms each, and 1 MiB
       ones run at 57 MB/s. The model completes a command and its data at
       once, and log 111 found an mmc request at 0.25 ms. The rest is the
       guest's own path: the system call, the block layer, dw_mmc's three
       commands (CMD23, CMD18, the automatic CMD12) with their interrupts,
       each with MMIO under the BQL, and dd's wake-up. Log 119's throwaway
       patch, a TLB kept across ASID changes, improved this by only 8 %.
     - **FlipCTL and the four networks.** Network > Wi-Fi > See visible
       networks lists all four: FlipperOneEmu-WPA2 (WPA2), FlipperOneEmu,
       FlipperOneEmu-WPA3 (WPA3), FlipperOneEmu-5G. Picking FlipperOneEmu-5G
       joins it ("Connected to: FlipperOneEmu-5G", the Wi-Fi icon in the
       status bar). Passphrases are left to nmcli, as in log 103: the panel
       link has no text, and FlipCTL's keyboard is a grid.
     - **FlipCTL's modem.** Network > 5G Modem shows "Modem: Not available".
       FlipCTL (6c8c74e, `crates/flipper-ui/src/sysinfo.rs` and `status.rs`)
       asks:
       - NetworkManager for a device of type gsm, cdma or wwan;
       - ModemManager (`mmcli -m N -J`, then the bearer's `-b`) for the
         model, operator, state, access technologies, signal quality, and
         the bearer's IPv4 address and interface;
       - and the modem itself through qmicli (`--device-open-proxy`): the
         serving system, the cell location and the signal strength (cell
         ID, TAC, MCC, MNC, PCI, EARFCN, band, RSRP, RSRQ, SINR).

       The status bar shows a modem's technology (5G, LTE, ...) and bars,
       from any interface whose uevent says DEVTYPE=wwan and from mmcli.
       So the modem it is written for is a QMI one, a Quectel on USB as its
       comments have it. Flipper OS has ModemManager 1.24 (enabled), libqmi
       1.36 with qmicli, libmbim 1.32, and the cdc_mbim, qmi_wwan, cdc_ncm
       and option modules. The M.2 slot's USB is on the board's hub
       (RESEARCH.md).

121. **A 5G modem in the M.2 slot: ModemManager registers it.** Log 120 found
     FlipCTL's 5G Modem page and status bar written for a QMI modem on USB.
     - **The slot.** M.2 Key B, its USB on the board's hub, port 4
       (RESEARCH.md), which the hub's model now has wired. Linux's tree has
       three lines for it:
       - `vcc3v3_m2`, the slot's 3.3 V: a fixed regulator on GPIO0_B1,
         always on;
       - FULL_CARD_POWER_OFF# (GPIO2_B3) and RESET# (GPIO3_C0), gpio-hogs
         that hold them released (active low, driven high);
       - and W_DISABLE1# and 2#, rfkill-gpio's "M.2 WWAN" and "M.2 GNSS".

       The board pulls the first three down: the card off until Linux drives
       them. The RK3576's GPIO model had every input pulled up, so the lines
       going high was no change, and the board never heard of it.
     - **The modem.** `run --modem` (the machine's `modem=on`) puts a Quectel
       RM520N-GL (2c7c:0801) there, on while all three lines are high. Its
       one interface is vendor-specific (ff/ff/ff), as the RM520N's QMI one
       is, and qmi_wwan takes it: cdc-wdm0, and wwan0, which udev renames
       wwu1u4.
       - QMI comes as CDC-WDM carries it: a QMUX frame by
         SEND_ENCAPSULATED_COMMAND. Each answer is queued, announced on the
         interrupt endpoint, and taken by GET_ENCAPSULATED_RESPONSE.
       - **CTL:** its services' versions, client IDs, sync.
       - **DMS:** Quectel, RM520N-GL, its revision (RM520NGLAAR03A07M4G),
         its IMEI and capabilities (UMTS, LTE, 5G NR), its operating mode,
         and the SIM's ICCID, IMSI and PIN status.
       - **UIM:** a USIM ready, its PIN disabled; EF_ICCID, EF_IMSI, EF_SPN
         and EF_AD (MCC 001, MNC 01: the ITU's test network).
       - **NAS:** registered at home while online. Serving System; System
         Info with LTE and EN-DC (an NR cell beside it); Signal Info for LTE
         and NR; Signal Strength; Cell Location Info (band 3, EARFCN 1850,
         PCI 101); Home Network; and PLMN Name, FlipperOneEmu.
       - **WDA:** the data format.
       - Anything else gets "invalid QMI command", as a modem's firmware
         answers, and is logged.
     - **What Flipper OS makes of it.**
       - ModemManager's quectel plugin, over QMI: enabled, registered home,
         operator FlipperOneEmu (00101), access technologies `lte, 5gnr`,
         signal 78 %, packet service attached.
       - NetworkManager lists cdc-wdm0 as a gsm device.
       - FlipCTL's status bar shows the signal's bars, but `--` for the
         technology (OS-06).
       - Its Network > 5G Modem page shows "FlipperOneEmu", "LTE/5GNR" and
         "Signal 78% (4/5)", but `--` for TAC, Cell ID, PLMN and PCI
         (OS-07): it runs qmicli through qmi-proxy as the desktop's user,
         which the proxy refuses. As root the same qmicli shows them.
     - **Not yet:** its data (WDS's network interface, raw IP through
       passt).
     - **Checked.**
       - linux_check now boots with `--modem`. It checks the modem on the
         hub's port 4, qmi_wwan's, registered (FlipperOneEmu, `lte,5gnr`,
         78 %), and NetworkManager's gsm device.
       - Its first run failed that check once: mmcli found no ModemManager
         on the bus, for a minute. That is not understood. In a boot left
         six minutes, ModemManager stays up (no restart), registered, and
         the check now prints the unit's state and journal if it happens
         again.
       - The second run passed (436 s), as did its U-Boot mode (261 s), its
         MaskROM mode (16 s) and the smoke test (51 s).

122. **The modem's data: a call, through passt.** Log 121's modem registered but
     made no call.
     - **WDS**, in the model:
       - Start Network: one call (handle 1). It is IPv4 only. A client
         whose IP family is 6 is refused with CallFailed and the verbose
         reason 3GPP 50 ("PDN type IPv4 only allowed"), as on a network
         without IPv6.
       - Stop Network.
       - Packet Service Status, and its indication when the modem goes off
         line (the call ended: "no service").
       - Current Settings: address, gateway, mask, DNS, MTU 1500.
       - Channel Rates: 75 and 600 Mbit/s, at most 550 Mbit/s and
         3.4 Gbit/s.
       - Packet Statistics: the call's counts.
       - Set IP Family (each client's), Indication Register.

       Out of a call, Current Settings, Channel Rates and Packet Statistics
       answer OutOfCall. Releasing the client that made a call ends it.
     - **Its data.** Raw IP on the bulk endpoints (WDA's format; qmi_wwan's
       `raw_ip`), each packet an Ethernet frame to and from its netdev. With
       `--modem` the launcher adds that netdev, `-nic passt,model=rm520n`,
       when passt is installed. The modem's addresses are passt's:
       - as it powers on, it asks passt's DHCP for them (DISCOVER, REQUEST)
         from a MAC of its own, and again if a call finds none yet;
       - it answers passt's ARP for its address;
       - passt gives the host's own address: 10.10.10.124/24 here, gateway
         and DNS 10.10.10.1;
       - passt's MTU is 65520, the call's 1500: a bigger packet from passt
         is dropped (and counted so), not cut.
     - **Fixed on the way.**
       - Get MSISDN's error was MissingArgument (0x11); NotProvisioned is
         0x10 (libqmi's `qmi-errors.h`).
       - DMS's UIM Get CK Status is answered: no lock on the SIM.
     - **What Flipper OS makes of it.**
       - A gsm connection of NetworkManager's (APN `internet`) connects.
         ModemManager asks for IPv4v6: its IPv6 call is refused
         (`ipv4-only-allowed`) and its IPv4 one comes up.
       - wwu1u4 gets 10.10.10.124/24 and a default route (metric 700), and
         pings to the gateway through it come back (2-7 ms).
       - mmcli's bearer shows its bytes. As root, qmicli shows the rates.
       - Low-power mode ends the call: the indication, the bearer
         disconnected, the address gone. Back online, NetworkManager
         connects again.
       - FlipCTL's 5G Modem page shows the address and the model, but `--`
         for Link (OS-08). It reads the interface's ethtool speed, which
         qmi_wwan never has: usbnet's link settings come only from an MII.
         The rates a fix could use are WDS's: as root,
         `qmicli --wds-get-channel-rates` shows them.
     - **Still answered as invalid**, which ModemManager passes over:
       - UIM's Get Slot Status, Refresh Register and Refresh Register All;
       - NAS's Get Technology Preference and Get Preferred Networks;
       - DMS's Get Band Capabilities;
       - WDS's Get Profile List, Get Autoconnect Settings, Get LTE Attach
         Parameters and Get LTE Attach PDN List.
     - **One card in the slot.** The board has one M.2 slot, Key B
       (RESEARCH.md), and the NVMe of `--nvme` was in it too. The launcher
       now refuses the two together. linux_check's modem checks move to its
       U-Boot mode, which boots without an NVMe; its default mode keeps the
       NVMe.
     - **Checked.**
       - linux_check, with passt: a call. NetworkManager connects it, an
         address on wwu1u4, three pings to the gateway through it, and
         ModemManager `connected`; hung up, `registered`.
       - The regression, twice: first with the modem and the NVMe in the
         default mode, then with the modem moved to the U-Boot mode. The
         second: smoke test 50 s, MaskROM 17 s, Linux 467 s (the NVMe),
         U-Boot 286 s (the modem: registered at 98 s, its call at 121 s);
         no failures.
       - By hand: the rates, the counters and CK status by qmicli as root,
         MSISDN's NotProvisioned, low-power mode ending the call, and an
         IPv6 call refused.

123. **A restart without the 10 s wait, and the M.2 card's power seen.**
     - **The card's power.** The board now logs the M.2 slot's card going on
       and off (qemu.log: "the M.2 slot's card is on", "off"). A reboot takes
       it, as on the device:
       - at the RK3576's reset its GPIO banks go back to inputs;
       - the board's pulls drop the slot's three lines (log 121), and the
         card is off;
       - it is on again when Linux's tree drives them (4 s after the
         restart), and ModemManager registers it again.

       `info usb` could not show this. QEMU lists a device on its port
       whether it is attached or not.
     - **A restart took 10 s.** While watching that, QEMU's monitor did not
       answer for 10 s at the RK3576's restart.
       - eu-stack sampled the main thread every 0.1 s. All of the time was
         in fo_rk_power_bh's address_space_write, inside
         tb_invalidate_phys_page_range__locked.
       - The cause: a direct boot's restart writes the kernel, its initrd
         and its tree back as they were loaded (~100 MB). The RAM under
         them still had the last run's translated code, so every page's
         blocks were invalidated one by one, with every vCPU paused and
         the main loop held.
     - **Now** the boot CPU writes them as safe work
       (async_safe_run_on_cpu): before it runs again, with every other CPU
       out of its loop.
       - It flushes every translated block first
         (tb_flush__exclusive_or_serial(), which needs that exclusive
         context), then writes the images, with nothing left to invalidate.
       - The board's "the M.2 slot's card is off" and "the RK3576 starts
         again" are now 1 ms apart, where they were 9.7 s.
     - **Checked.**
       - The regression: smoke test 45 s, MaskROM 16 s, Linux 411 s (from
         467 s; it restarts the RK3576 twice, by a reboot and by its power
         off and on), U-Boot 279 s. No failures.
       - By hand: after a reboot the modem is on USB again, and
         ModemManager registers it.

124. **A UFS as its maker ships it, provisioned by the installer.** PLAN's
     last storage item: a UFS reprovisioned.
     - **What the installer does.** Its source is public
       (github.com/flipperdevices/flipperos-installer: src/core/provision.rs,
       ufs.rs). It compares the device's configuration descriptor with its
       scheme (config/flipperos-ufs.toml). Its "Reprovision UFS…" then:
       1. writes the descriptor (index 0, after any index holding LUs 8-31)
          and `bBootLunEn` (A);
       2. sets `fDeviceInit` and waits for the device to clear it. "The
          device only rebuilds them when it next initialises", as Rockchip's
          USB-plug loader also does it from the mask ROM;
       3. deletes the data LUs' SCSI devices and rescans the host.

       Its tests carry the real parts' descriptors. The Foresee 64 GB ships
       with one LU covering all of it (15260 allocation units) and its boot
       feature off.
     - **Patch 0030 (hw/ufs).**
       - A configuration written is checked against the device:
         - its LUs (LUs 0-7 have drives);
         - 4 KiB blocks;
         - normal or enhanced1 memory;
         - the allocation units it has, and enhanced1's ceiling;
         - a shared WriteBooster buffer that keeps user space.

         It reads back as written until `fDeviceInit` applies it.
       - Applying it:
         - the header goes to the device descriptor (`bBootEnable` and the
           rest);
         - each LU goes to its unit descriptor, and its drive is cut to
           the capacity its allocation units give. What it held is gone,
           as when the device rebuilds its mapping: the drive is truncated
           to nothing, then grown, by QEMU's own block_resize recipe;
         - a disabled LU no longer answers. REPORT LUNS leaves it out, and
           a command to it is answered as one to an LU that is not there.
       - The device keeps its configuration in its nvram, beside
         `bBootLunEn`, and its LUs take it as they come up. With none kept,
         they take their properties (`enabled`, `alloc-units`), and the
         device keeps that.
       - The device has a capacity of its own (its geometry's: QEMU's added
         its LUs up). With `factory` it comes as its maker ships it.
     - **The machine.**
       - LUs 0-7 sit on drives ufs and ufs1-ufs7: the launcher's images,
         sparse, which the device sizes.
       - The scheme's LUs are set by their allocation units: LU 0 15218,
         the boot LUs 4, recovery 32. These are the same sizes as before.
         LUs 4-7 are disabled.
       - `ufs-factory` is the launcher's `run --ufs-factory`, for a new
         device.
       - The boot ROM reads the configuration kept: the LU whose boot LUN ID
         is `bBootLunEn`'s, and none while the boot feature is off.
     - **A device from before.** Its images are as the old launcher made
       them: LU 0's 64 GB seen through a smaller view, and no configuration
       kept. The device sizes LU 0 to its allocation units (the same view)
       and keeps the configuration. Its data and `bBootLunEn` stay.
     - **The installer itself.** Its newest build (#85, installer 45facd5),
       on a factory device:
       - Target device lists "/dev/sda [UFS] … 59.6 GiB" and "Reprovision
         UFS… unprovisioned".
       - Its prompt: "LU 0: 59.6 GiB → 59.4 GiB; LU 1: absent → 16.0 MiB
         boot A; LU 2: absent → 16.0 MiB boot B; LU 3: absent → 128.0 MiB.
         The boot feature is off, so the board cannot boot. Active boot LU:
         none → A".
       - Confirmed: "/dev/sda … 59.4 GiB", "Reprovision UFS… ok".
       - What it wrote: LU 0 15218 units, boot LUs 4 each and recovery 32
         (enhanced1), its boot feature on, a shared WriteBooster buffer of
         1024. These are the bytes linux_check now writes.
     - **scripts/ufs_provision.py.** The installer's steps over the BSG
       node: descriptors, attributes, flags, and `provision`. Standard
       library only, sent in over the console.
     - **Checked.**
       - linux_check's default mode now starts its UFS as its maker ships
         it, and provisions it as the installer does. It sees one LU of
         64.0 GB with its boot feature off (at 76.8 s), and the scheme's
         four LUs, boot LU A enabled, 12 s later.
       - The regression: smoke test 47 s, MaskROM 16 s, Linux 410 s,
         U-Boot 285 s. No failures.
       - By hand: a restart keeps the provisioned layout and what was
         written to it, and a device from before comes up as it was.

125. **TICKS: the timers and the watchdog on their ticks.** PLAN's M1 had
     "TICKS to come". The RP2350's tick generators were an unimplemented
     block, and TIMER0, TIMER1 and the watchdog counted from the reset.
     - **What starts them.** From the boot ROM's source
       (third_party/pico-bootrom-rp2350):
       - a reboot through the watchdog starts the watchdog's tick if it
         does not run ("we probably got here from a cold boot"), at 12
         cycles of clk_ref (the ROSC, about 12 MHz);
       - BOOTSEL's USB boot starts TIMER0's and the watchdog's at 24 cycles
         (clk_ref at 24 MHz from the USB PLL).

       And from the MCU firmware, with unimp logged across a reset: the SDK
       starts all six at its start, CYCLES 12 (the XOSC's 12 MHz) and then
       ENABLE, in tick_gen_num_t's order. Nothing reads RUNNING.
     - **The model.**
       - TICKS' six generators: CTRL (ENABLE, and RUNNING read only),
         CYCLES (kept) and COUNT. They are stopped from a reset.
       - A generator ticks every 1 µs while it runs. Every path sets
         CYCLES for that (clk_ref's MHz), so CYCLES is not acted on.
       - TIMER0 and TIMER1 count only while their tick runs, stopped as
         PAUSE stops them.
       - The watchdog runs down only while it is enabled and its tick
         runs, and its TIME holds while it does not. It used to read back
         LOAD's value then.
     - **Checked.**
       - On a running MCU: all six generators read ENABLE and RUNNING with
         CYCLES 12, and TIMER0 counts from its tick's start.
       - The regression: smoke test 52 s, MaskROM 16 s, Linux 421 s,
         U-Boot 289 s. And linux_check's MCU update (203 s), whose boots go
         through the boot ROM's watchdog reboot. No failures.

126. **Where an SD read's time goes; two experiments not kept.** No change
     to the emulator. These are notes for what comes next.
     - **The boot now.** systemd-analyze: 18.6 s in the kernel and 43.3 s in
       userspace, 61.9 s in all.
       - In the kernel's log, /init starts at 8.4 s, and the root's systemd
         at about 18.6 s.
       - journalctl stamps the kernel's messages 28.86 s later than dmesg
         does. The guest's own clocks agree with each other (printk,
         /proc/uptime and the timer list read the same), so that offset is
         journald's.
     - **4 KiB random reads** (fio, an idle guest): the microSD card does 145
       IOPS, 6.7 ms each; the UFS 841, 1.14 ms each. A real UHS-I card does
       over 1500.
     - **The SD host's interrupt is not the cost.** Timed in the model, from
       the line raised to the guest's handler reading MINTSTS:
       - in a boot, of 3,500 interrupts 97 % were handled within 0.5 ms,
         and one took over 5 ms;
       - in 300 reads of 4 KiB (6.4 ms each), still mostly within 0.5 ms.

       Flipper's dw_mmc still warns now and then ("Interrupt latency, state
       1 (watched 0x1)"): its watchdog, about 10 ms, found CMD_DONE latched
       and not yet handled.
     - **What is.** The read's path across the guest's CPUs, from a trace of
       the block, mmc and IPI events and the reader's wake-ups:
       1. a kworker on the reader's CPU issues the request;
       2. the interrupt and the completion run on CPU 0 (dw-mci's affinity,
          about 2.2 interrupts a read);
       3. the block layer sends the completion back to the submitting CPU
          by IPI;
       4. the reader is woken.

       Each hop wakes a vCPU thread that has gone to sleep. On this host
       (the powersave governor, C-states down to C9 at 480 µs) that costs
       from a fraction of a millisecond to several. With the guest busier,
       traced, the same read took 3 ms.
     - **Two experiments, not kept.**
       - A halted vCPU polling for 150 µs before it sleeps, in TCG's thread
         loop: the card 5.6 ms a read, the UFS worse (1.69 ms: the polling
         threads take the host's cores from QEMU's own), the boot 64 s.
       - The host's cores kept awake by 16 low-priority spinning processes:
         the boot took 3 min 34 s. They took the cores from QEMU, so this
         measured nothing about C-states.
     - **So** a boot is bound by these hops' latency, which is the host's,
       and the host's power settings are not the emulator's to change.

127. **The speaker's volume: AVRCP's target, absolute volume.** The speaker
     (logs 114-115) advertised AVRCP in its inquiry response but had no
     record for it and refused its channel, so PipeWire scaled the samples
     itself. A real Bluetooth speaker takes its volume from the host.
     - **SDP: a second record**, an AVRCP target: AVCTP 1.4 on PSM 0x17,
       AVRCP 1.6, category 2 (an amplifier). SDP's search now matches a
       pattern as the specification has it (each of its UUIDs in the
       record) and answers with each record that matches.
     - **AVCTP and AVRCP**, the target's side:
       - UNIT INFO and SUBUNIT INFO (a panel);
       - PASS THROUGH's keys, taken;
       - of the vendor-dependent PDUs: GetCapabilities (the Bluetooth
         SIG's company, and the one event it has, VOLUME_CHANGED);
         RegisterNotification for it (INTERIM, its volume: half, 64, from
         the start); SetAbsoluteVolume (ACCEPTED), logged ("the speaker's
         volume: N of 127").

       Any other PDU is rejected (invalid command), and a frame for another
       profile is answered as such (IPID). Its volume is not applied to the
       SBC it writes to its file.
     - **What Flipper OS makes of it.**
       - BlueZ lists its A/V Remote Control Target, and the A2DP transport
         has a `Volume`, the speaker's 64.
       - Set on the transport (busctl), it reaches the speaker
         (SetAbsoluteVolume, 32).
       - PipeWire reads it as the sink's volume after a connection, and
         while the speaker plays, a volume set on the sink (wpctl, 0.7)
         goes to the speaker: 89 of 127. While the speaker is idle,
         PipeWire keeps the volume to itself.
     - **Checked.**
       - linux_check: while its tone plays to the speaker, the sink's
         volume is set to 0.4 from PipeWire. The transport reads back 51,
         and the speaker logs "51 of 127".
       - The regression: smoke test 50 s, MaskROM 16 s, U-Boot 285 s, and
         Linux 431 s after one fix. Its first run printed the console
         shell's job-control lines into the check's output; the playback
         now runs in a subshell.

128. **The MCU's OTP, as the chip leaves the factory.** The RP2350's OTP
     read as blank (unimplemented), so the MCU firmware's `device_info`
     gave `rp2350_hardware_uid: 0000000000000000` on every device. A real
     chip leaves the factory with rows programmed (the SDK's otp_data.h):
     - CHIPID0-3, a random 64-bit public ID. The boot ROM copies it to its
       own RAM at each boot, and its get_sys_info gives it, which is the
       SDK's unique board ID; BOOTSEL's USB serial number is made from it;
     - RANDID0-7, a random 128-bit private one;
     - the oscillators' measured frequencies; NUM_GPIOS (48 on the QFN80);
     - INFO_CRC0/1, a CRC32 of rows 0x00-0x35.

     Each is written with ECC: 16 data bits, 6 Hamming parity bits and 2
     bits of "bit repair by polarity".
     - **The model.**
       - The OTP is the device's own: devices/NAME/mcu-otp.bin, its 4096
         rows raw, which the launcher creates blank.
       - A blank one is manufactured as the device first starts: CHIPID and
         RANDID random (QEMU's guest random source, which -seed makes
         repeat), NUM_GPIOS 48 and the INFO CRC. Each row gets the boot
         ROM's ECC (its parity table, from third_party/pico-bootrom-rp2350)
         and is written back.
       - The oscillators' calibrations stay blank: there is no measured
         value to give them.
       - Its four windows answer: OTP_DATA, ECC reads, 2 bytes a row
         (both BRP bits set: the row inverted); OTP_DATA_RAW, 4 bytes a
         row; and the guarded twins of each.
       - Programming (SBPI, the boot ROM's otp_access writes, the
         firmware's `otp whitelabel`) is not modelled yet.
     - **Seen.** `device_info`: `rp2350_hardware_uid: f4aa2432b926a5be`,
       CHIPID's rows a5be b926 2432 f4aa in the SDK's order, the same after
       a restart. NUM_GPIOS reads 48, and the INFO CRC checks out (zlib's
       CRC32 over the rows).
     - **Checked.**
       - The smoke test now reads `device_info` and checks its UID against
         the OTP image's CHIPID (56dab19c8e682238 in its run: each new
         device its own).
       - The regression: smoke test 47 s (52 s with the new check),
         MaskROM 16 s, Linux 426 s, U-Boot 274 s. No failures.

129. **The MCU's OTP programmed: the firmware's white label.** Log 128's
     OTP could be read but not written. The boot ROM programs it for any
     writer (its otp_access: the firmware, PICOBOOT's OTP writes) through
     SBPI, the OTP controller's serial bus to its macro
     (third_party/pico-bootrom-rp2350, varm_otp.c):
     1. an instruction (SBPI_INSTR, EXEC) writes a byte to a target's
        register, reads one back (SBPI_RDATA), or gives a command;
     2. the DAP's registers take the row (CQ0-1) and its 24 bits (DR0, DR1,
        ECC: the boot ROM computes the ECC itself and programs raw);
     3. the PMC's START programs the row, and its CTRL_STATUS is polled
        until it is no longer busy.
     - **The model.** Each instruction is done at once (SBPI_STATUS's
       INSTR_DONE, cleared by writing 1s). The DAP's and the PMC's
       registers keep their bytes, and the PMC is never busy. START ORs the
       DAP's 24 bits into the row, since a fuse is only ever set, and the
       device's image keeps it.
     - **The firmware's white label.** `otp whitelabel 1 2 3` (FIRMWARE_ID,
       BODY_ID, CONNECTIVITY_ID): "Programming USB white label in OTP with
       F1B2C3 … written to OTP successfully". It programmed:
       - USB_BOOT_FLAGS (rows 0x59-0x5b, three copies);
       - USB_WHITE_LABEL_ADDR (0x5c: 0x400);
       - the label itself at rows 0x400-0x459: VID 0x37c1, PID 0xf102 and
         its strings.

       Started with BOOTSEL held, the boot ROM's USB boot is now
       `37c1:f102 "Flipper FZCO" "Flipper One MCU Bootloader" (serial
       F4AA2432B926A5BE)`, the serial being the chip's CHIPID. It was
       Raspberry Pi's 2e8a:000f with a serial of zeros. A Flipper One is
       presumably labelled so at the factory, but its IDs are not known
       here, so a new device's OTP is left unlabelled.
     - **Checked.**
       - The smoke test now has its device's firmware write the label, then
         starts it with BOOTSEL held and expects the boot ROM's USB as the
         label has it, its serial the chip's ID.
       - The regression: smoke test 50 s, MaskROM 17 s, Linux 429 s,
         U-Boot 281 s. No failures.

130. **The Flipper's sound on this PC's, live.** `run --audio` had a WAV
     file or a driver QEMU was built with. This QEMU has none for this
     PC's sound (its configure found no libpulse, alsa, libpipewire or
     sdl2; installing their development packages is the PC owner's call),
     so the sound could only be heard afterwards.
     - **`run --audio pc`:**
       - QEMU's wav backend writes into a FIFO (devices/NAME/audio.fifo).
         The launcher holds the FIFO open, so QEMU's open of it never
         waits for a reader.
       - scripts/fo_sound.py takes that descriptor, skips the WAV header,
         and plays the rest through PipeWire's pw-play (raw, 48 kHz,
         stereo, s16) as it comes.
       - It always drains the FIFO. What the player cannot take at once is
         dropped, in whole frames, so QEMU never waits on it.
       - It ends when QEMU does; its counts go to devices/NAME/sound.log.
       - FO_SOUND_VOLUME sets the player's volume, which let the check run
         silent.
     - **Seen.** At volume 0, two tones of 3 s from Flipper OS (aplay on
       its NAU8822): pw-play read 574 KB for the second, which is 3 s of
       48 kHz 16-bit stereo. After the stop: "QEMU ended; 1145736 bytes
       played, 0 dropped", and the helper gone. QEMU's wav backend writes
       only while the codec plays, so a silent device costs nothing.
     - **Checked.** The smoke test (45 s) and linux_check (402 s), whose
       runs all go through the launcher's changed start; no failures. The
       regression does not use `--audio pc`: it plays sound on the PC.

131. **Flipper OS build 2505 and MCU firmware dev-27112026-ecad3c03.** The emulator
     had been run on build 2501 and an older MCU firmware. Both newest builds were
     fetched and the full regression run on them. Four things in them are new to the
     emulator.
     - **The MCU firmware's OTP blocks.** `otp whitelabel` is gone.
       - The firmware keeps three blocks in the OTP: the board, the device, and
         signatures of both (its docs/OTP.md). They are built off the device (its
         scripts/otp.py) and written with `otp program OTP<n> <hex>`, after a y/n.
       - Block 1, the board, must carry this chip's ID. Writing it also writes the
         USB white label, and the firmware locks the pages it wrote: their lock rows
         (read only to Secure, Non-secure and the bootloader), and `SW_LOCKn` until
         the next reset.
       - All of it goes through the boot ROM's otp_access, which the model already
         ran (log 129).
       - **The model:** the chip loads `SW_LOCKn` from the pages' lock rows at reset.
         The model had cleared them, so a locked page was open again at the next
         start. It now loads them, each bit by two of its three copies (`PAGEn_LOCK1`;
         the key locks of `PAGEn_LOCK0` are not modelled).
       - **The smoke test** builds block 1 for its chip and writes it. `device_info`
         reads it back: valid, `1.F1.B1.C1`, the chip's ID, the white label too.
         After the restart with BOOTSEL held, pages 3, 16 and 17 read 5 (read only)
         and page 4 is open. The boot ROM's USB is then as the label has it.
     - **No console on HDMI (OS-09).**
       - 2505's kernel took the fbdev client out of the Flipper's display driver.
         The HDMI/DP framebuffer is fb0 now, and there is no fb1.
       - The boot entries still have `fbcon=map:1`, which maps every console to the
         missing fb1, so the monitor stayed black (0 % lit).
       - The check now finds the framebuffer named rockchipdrmfb and maps the
         consoles there itself (`FBIOPUT_CON2FBMAP`); the console then shows on the
         monitor.
     - **No Bluetooth audio (OS-10).**
       - FlipCTL 5339d64 runs outside a login session. Until then its unit's
         `PAMName=login` on seat1 was the user's active seat.
       - WirePlumber's Bluetooth monitor waits for an active seat ("Seat state
         changed: online"), so it registered no A2DP endpoints, and the speaker's
         connect failed (`br-connection-profile-unavailable`).
       - When BlueZ has no Audio Source, the check now turns seat monitoring off
         for the user and restarts WirePlumber. The check's line says so, and the
         drop-in is removed after the speaker's checks.
       - The speaker then connects and plays as on 2501: 440 Hz for 3.96 s, its
         volume 51 of 127.
     - **The checks' kept card**, not 2505's doing. The Linux check keeps its
       first run's card, as it is after its checks, for the runs after it. The
       2501 card was kept before the Wi-Fi checks joined networks; the new 2505
       card remembered them.
       - In the next Linux run, NetworkManager joined one at boot, so the Wi-Fi
         checks found it connected. The check now forgets saved networks before
         them (and, with log 132's step, the ones it joined after them).
       - The U-Boot run's modem call failed (`nmcli connection up
         FlipperOneEmu-5G`, exit 4): NetworkManager started the remembered 5 GHz
         Wi-Fi network of that name, not the modem's connection. Its journal
         from that boot shows the activation on the Wi-Fi interface. Once, the
         modem's connection still came up through autoconnect.
       - The modem's connection is FlipperOneEmu-Modem now, without autoconnect.
     - **Checked.** The full regression on build 2505 and dev-27112026-ecad3c03
       (with log 132's model) passes: the smoke test (42 s), MaskROM (16 s),
       linux_check (435 s, from the kept card) and its U-Boot run (254 s).

132. **Wi-Fi monitor mode: the air as a monitor hears it.** Flipper OS 2505's FlipCTL
     (629957f5, "Lend the onboard Wi-Fi in monitor mode") lends the MT7921 to apps in
     monitor mode, and its new Wi-Fi Scanner app watches a network that way: its
     clients, their traffic and peers, their names and kinds, and Locate, a signal
     reading. The model's sniffer answered its commands but put nothing on the air,
     so a monitor heard nothing.
     - **What FlipCTL does** (its `wifi-monitor` claim, `crates/flipper-ui/src/claim.rs`):
       - It finds the chip at USB path `2-1.1`, where the emulator has it too.
       - It changes NetworkManager's interface's type to monitor (FCS
         failures, control frames, other BSSs) and moves its phy into the
         app's network namespace.
       - The firmware's RX filter keeps dropping unicast between other stations
         after a scan (`DROP_OTHER_UC`, bit 18 of RMAC's `RFCR`). The 2505 kernel
         lacks the patch that clears it in monitor mode, so the claim clears it
         itself through mt76's debugfs (`regidx`, `regval`).
       - The app tunes over nl80211, reads frames off a packet socket (radiotap
         and 802.11), and asks for the channel's survey every second.
     - **The model** (`mt7921.c`, "the air, as a monitor hears"):
       - The firmware's SNIFFER command (on or off, its channel) starts and stops
         the air.
       - On the channel, each network's beacon comes every 102.4 ms, and their
         clients work:
         - a phone streams video on the open 2.4 GHz network;
         - a laptop browses there, asleep between pages (power save), with mDNS
           to its group; it joins 15 s after the sniffer comes on and leaves at
           100 s, every two minutes;
         - a speaker plays on the WPA2 network (protected frames, one in eight
           retried);
         - a tablet downloads on the 5 GHz network (HE-MCS 9, 80 MHz);
         - a TV sleeps on the WPA3 network, waking every 30 s.
       - Each client has its own address (locally administered), signal (−55 to
         −71 dBm; the AP −42) and rate. It says what it is in its probes, every
         10 s: WPS's name, maker, model and kind ("FlipperOneEmu Phone", 10/5),
         and the TV's Wi-Fi Direct device info.
       - `RFCR` is a register now. The RAM firmware's start sets it up as a
         station's. `SET_RX_FILTER`'s flags let in what they name, and its bit
         operations set and clear bits. A scan sets `DROP_OTHER_UC`, and a
         register write clears it. Of its bits, that one is applied: unicast to
         other stations is dropped while it is set.
       - The survey's counters: MIB's busy time (`SDR9`) and other BSSs' airtime
         (`AIRTIME14`) are the airtime of what the sniffer hears, plus a share
         from networks too far to hear (6 % on 2.4 GHz, 2 % on 5 GHz). Reading
         a counter clears it.
     - **Seen.**
       - With the bit set, 3 s on channel 6 held the two networks' beacons and
         the laptop's probe, and no unicast.
       - Cleared, 10 s held 1129 frames:
         - the phone's 300 frames down and its Block Acks;
         - the laptop's authentication, association, null frames and mDNS;
         - the speaker's 282 protected frames, 31 retried;
         - each transmitter at its signal, at HT rates.
       - On channel 36 at 80 MHz: the tablet's download at HE rates, and the
         TV's Wi-Fi Direct probe ("FlipperOneEmu TV", kind 7/1).
       - The survey read 7.7 % busy on channel 6 and 3.0 % on 36.
       - Made managed again, the interface was NetworkManager's, and its scan
         found the four networks.
     - **The Wi-Fi Scanner itself** is not in the 2505 image (apps are installed
       apart), so it was not run. scripts/wifi_sniff.py reads what a monitor
       hears the way the app does: a packet socket, radiotap's signal, channel
       and PHY, and the 802.11 frames, with WPS's and Wi-Fi Direct's names.
     - **OS-11, found by the check.** In the Linux check, after its joins, the
       monitor heard nothing on channel 6, though the sniffer was on there and
       the survey's busy time grew.
       - The frames reached Linux and mac80211 dropped them. Its monitor RX
         (`ieee80211_rx_monitor`) skips a monitor interface whose own channel
         (`bss_conf.chanreq.oper`) is not the frame's.
       - An interface made a monitor by changing its type keeps its last
         association's channel, here 36. Tuned to 36, it heard. A monitor
         interface made anew heard channel 6.
       - FlipCTL's claim changes NetworkManager's interface's type. So the
         Wi-Fi Scanner hears only the channel the Flipper was last connected on.
       - The check makes a monitor of its own (`mon0`), as a fix would.
     - **The sniffer off with the last device.** mt76 sends no SNIFFER off when
       the last monitor interface goes, so the model's air ran on through the
       next managed session. The model now stops the sniffer when
       `DEV_INFO_UPDATE` leaves no device active. The firmware's own rule is
       not known; with no device left, there is nothing to hear for.
     - **Checked.** linux_check's new monitor steps (on `mon0`) pass:
       - channel 6 with the filter as a scan left it: the beacons, no unicast;
       - cleared, 15 s: the clients at their signals, the laptop joining, and the
         phone, laptop and speaker named by their WPS;
       - channel 36 at 80 MHz: the tablet's download at HE rates, the survey busy;
       - `mon0` gone, the sniffer off, and the interface NetworkManager's again.
       The full regression passes (log 131): linux_check in 435 s.

133. **FlipCTL's apps in the emulator, and a way to make them.** M6's first two
     items: apps as the device runs them, and a developer's loop.
     - **What an app is** (flipctl-slint, `crates/flipper-ui`):
       - an AppImage with `app.toml` at the root of its squashfs, or one Python file
         with its manifest in a `# /// flipctl` block (name, an icon as a data URI);
       - FlipCTL reads both without running them, from `~/Apps` (folders are the
         Apps menu's);
       - a script runs on the catalogue's Python Runtime, whose `flipctl` package
         draws with the panel's own widgets.
       - The App Manager installs from a catalogue (flipctl-apps' `apps.toml`: path,
         url, SHA-256, size; a script's `runtime`, a runtime's `provides`).
       - FlipCTL's socket (`/run/user/1000/flipctl.sock`) takes `open PATH`, which
         also reads the folders again.
     - **The Wi-Fi Scanner** (the catalogue's AppImage, put in `~/Apps/Network` as the
       App Manager would) ran from the panel against log 132's monitor mode:
       - It listed the four networks, with bands, channels, widths and security.
       - Analyzing FlipperOneEmu claimed the Wi-Fi from FlipCTL; the sniffer came on,
         on channel 6. Its traffic view: about 370 kbit/s down, the channel busy, "2
         active, 2 seen" once the laptop had joined.
       - Its clients: FlipperOneEmu Phone (Phone, random MAC, -55 dBm) and Laptop
         (-62).
       - Left, it gave the Wi-Fi back: the sniffer off, NetworkManager's interface
         made anew.
     - **The loop** (the launcher):
       - `app install FILE` serves the file once on this PC's loopback, which the
         device reaches through passt's gateway.
       - `app install NAME` has the device fetch the catalogue's entry, and the
         runtime a script needs, as the App Manager does. Both are checked against
         the SHA-256 and size, and renamed into place only when whole.
       - `app open`, `app list` and `key` complete it. The device's side is
         scripts/fo_app.py, sent in over the console.
       - Ping and the Python Runtime from the catalogue came in 5 s, and Ping ran
         (2 ms to the gateway).
     - **An example against a module.** `examples/modem-status.fap.py` reads the 5G
       module through ModemManager, as an app on the device would. In the emulator,
       with `run --modem`, it shows the RM520N-GL registered on FlipperOneEmu, LTE and
       5G NR, its signal at 78 %.
     - **What a developer meets here.**
       - The Python Runtime takes about half a minute to draw its first frame on the
         emulated cores. FlipCTL gives the panel back after 10 s and keeps its spinner
         up until a key brings the app in front.
       - A file changed in `~/Apps` is listed anew from the next `open`
         (`install --open`).
       - An icon is a 14x14 RGBA PNG, opaque white on transparent, as the
         catalogue's are: a 1-bit grey one shows as a block.
     - **Checked.** By hand on build 2505: the installs, Ping, the Wi-Fi Scanner and
       the example, each on the panel. None of it is in the regression, which runs
       without the internet the catalogue needs.

134. **The 5G module as the RM520N-GL is: its serial ports, AT, GNSS.** The model
     was the module's QMI interface alone, on the hub's high-speed port 4. Flipper's
     test page for the module (`testing/RM520N-GL.md`, with an `lsusb -v` of the
     same layout on the RM530N page) shows the real one.
     - **On USB.** It is a USB 3 device on the hub's SuperSpeed port 4 (`2-1.4`)
       with five vendor interfaces (configuration DIAG_SER_RMNET):
       - 0, DIAG; 1, the GNSS receiver's NMEA; 2 and 3, AT commands. Linux's
         `option` makes these `ttyUSB0`-`3`.
       - 4, QMI, with its data endpoints, `qmi_wwan`'s: `cdc-wdm0` and
         `wwu1u4i4`.
       - The model has those interfaces now, endpoint for endpoint (QMI's bulk ones
         bursting 6 in and 2 out at SuperSpeed), with bcdDevice 5.04 and 896 mA.
       - ModemManager's ports are the device's: `cdc-wdm0 (qmi)`, `ttyUSB0
         (ignored)`, `ttyUSB1 (gps)`, `ttyUSB2 (at)`, `ttyUSB3 (at)`, `wwu1u4i4
         (net)`. Its location capabilities are the device's too.
     - **AT.** Both AT ports take Quectel's commands as ModemManager and an app use
       them, answered from the QMI side's state:
       - who it is: ATI, +CGMI/+CGMM/+CGMR, +QGMR, the IMEI, IMSI and ICCID;
       - the SIM: +CPIN, +QSIMSTAT, +QSIMDET;
       - the network: +CSQ, the four registrations, +COPS, +QNWINFO, +QSPN,
         +QENG="servingcell" (the LTE cell and the NR5G-NSA one), +QRSRP, +QRSRQ,
         +QSINR;
       - the rest: +CFUN (DMS's operating mode; 4 drops the call), the PDP
         context, +CCLK, +CTZU, +QTEMP, and GNSS's +QGPS, +QGPSEND, +QGPSLOC,
         +QGPSCFG and +QGPSXTRA.
       - Echo is on until ATE0, as on the module. What it does not know gets
         ERROR (or +CME ERROR after +CMEE) and is logged: ModemManager's start
         asks for SMS storage, a SIM file, cell broadcast and fast boot, and does
         without them.
     - **GNSS**, as Flipper's test page runs it:
       - Only ModemManager's gps-unmanaged works on the module, so that is how it
         starts. Its sequence is +QGPSXTRA=1 then +QGPS=1, and the first, refused at
         first, failed the whole enable.
       - The NMEA comes off `ttyUSB1`, read raw: $GPGGA, $GPRMC, $GPVTG and $GPGSA
         once a second, GPS only as on the module. They are empty, with no fix, for
         8 s, then carry a fix with eight satellites and the host's UTC time.
       - The fix is where `run --gnss LAT,LON[,ALT]` puts it: the Royal Observatory
         at Greenwich unless told, a public place and nobody's own.
       - W_DISABLE2# low (rfkill's "M.2 WWAN (WDISABLE2)", GPIO4_A0) stops it, as on
         the module.
     - **Seen.** With `--gnss 48.85826,2.29450,35`, ModemManager's gps-unmanaged
       enable succeeded and `ttyUSB1` gave `$GPGGA,...,4851.495600,N,00217.670000,
       E,1,08,0.9,35.0,M,...`. Registration and the data call are as before, on
       `wwu1u4i4`.
     - **Checked.** linux_check's U-Boot run checks the module's USB 3 layout, the
       drivers on each interface, ModemManager's ports, a GNSS fix read off
       `ttyUSB1`, and the call on `wwu1u4i4`. The full regression passes: the smoke
       test (42 s), MaskROM (16 s), linux_check (398 s) and its U-Boot run (269 s).

135. **The SDR as Flipper's apps have it today: the MT7921 through BirriaSDR.**
     BirriaSDR (flipperdevices/BirriaSDR) makes a receiver of the Wi-Fi chip; FlipCTL
     lends the chip to an app (its `mt7921` claim: the drivers unloaded, an rfkill power
     cycle, the USB node the app's), and its FPV Receiver bundles the library. The
     release it bundles, v0.1.0-flipperone.3, is 41 commits past the main branch that a
     first reading covered, and changes what the chip sends: events of 8,320 bytes, a
     header of 128 bytes before the I/Q (44 before, and a 4-byte trailer after), and a
     program of 1,664 bytes (1,632).
     - **What BirriaSDR does with the chip.** With no driver on it and the chip cold, it
       boots a program of its own by the boot ROM's download, as mt76 boots the
       vendor's firmware: TARGET_ADDRESS_LEN for 0x00915000, the image on OUT 0x04,
       FW_START. The program streams to IN 0x84 what the capture engine (ICAP) writes to
       SRAM, 8,192 bytes of I/Q an event, while the host tunes, sets the gain and the
       filter over the RF SPI bridge and the chip's registers.
     - **The model** (`mt7921_sdr.c`) cannot run the program's NDS32 code. It knows the
       program by its SHA-256 (the release's, 086ff3b4...; the main branch's, 80d343a0...)
       and does what it does, as the host sees it:
       - its mailbox (0x02038360): at its start the nonce's answer, state 1 and the boot
         magic, last; GO (+60) starts the stream, STOP (+36) ends it, a packet limit
         (+32) ends it by itself; the counts, then the terminal state (2 or 3), last;
       - its events: the sequence from 0 and the boot's nonce, as many to a USB transfer
         as the UDMA's aggregation (0x74000018) lets the chip put there (16 at the
         release's 128 KiB), after the ROM's 40-byte FW_START ACK;
       - the samples: dense at 40 and 80 MSps, packed at 10 and 20 (two words and two of
         zeros), the rate as the capture's tap and packer say (0x830ad448[19:18],
         0x800210b8[17]);
       - the RF bridge (0x7c004000) to ports 0, 1 and 5 (TOP) as register files: TOP's
         ID, the VCO calibrated, a synthesizer's LOAD bit clearing itself; RF0's
         secondary synthesizer word (0xca8) tunes the receiver, its band by RF0
         0x160[29]; the gain from the forced codes (0x830000c4, 0x83000108; chain 1's
         0x10000 above) by BirriaSDR's own calibration, else the chip's AGC; the
         filter's width from RF0 0x160[31:30] and 0x83081000[30:28];
       - pacing: an event is made when the host's IN transfer asks for it, never ahead
         of the rate's real time. A reader that holds back (the library's recovering
         mode stops resubmitting when its queue is full) only slows the stream: no
         overrun, no gap marker.
     - **The chip around it.**
       - The WFSYS reset keeps the ROM's patch, as on the chip (only a power cycle
         clears it): BirriaSDR's program needs a chip no driver patched, which
         FlipCTL's claim gives it. The model used to clear the patch with that reset;
         mt76 takes a patch already there in its stride (PATCH_IS_DL).
       - `birria_burst` (the FPV Receiver runs it on the chip it is lent) writes the
         configuration descriptor's RAM copy (0x7c0531c8: 0x84's companion, burst 3)
         and resets the port. The next USB reset brings that descriptor in; Linux
         finds it changed ("device firmware changed") and enumerates the chip again at
         a new address, which the app waits for.
       - The bridge's writes are vendor requests 0x40/0x66, which the model did not
         take before; its reads, 0xc0/0x63, it did.
     - **What it hears**, at the levels an antenna would have them: thermal noise (8 dB
       noise figure), the LO's leak at DC; carriers at 2425, 2452.5 and 5500 MHz; the
       Wi-Fi model's networks on their channels (`run --wifi`: OFDM frames, each
       network's beacon every 102.4 ms, other traffic); an analog FPV transmitter on F4
       (5800 MHz, FM at 4 MHz deviation): PAL with its colour burst, colour bars, a box
       moving across, a grey ramp.
     - **Seen**, with the chip borrowed as FlipCTL lends it:
       - libbirriasdr, the release's, through Python's ctypes in the device: finite
         reads at 10, 20, 40 and 80 MSps, each carrier at its offset and its level
         (at the library's default gain, 2425 MHz at -40 dBFS seen from 2437 MHz, the
         one at 2452.5 MHz 12 dB below; 5500 MHz at 80 MSps), state 2. An
         asynchronous read of 10 s at 20 MSps, recovering, then cancelled: 153 million
         samples (about 15 MSps averaged, the boot included), no gap, STOP's state 3.
         Without recovery the same read overran at once, its queue full behind a
         Python callback: as on the device with a consumer that slow.
       - FlipCTL's FPV Receiver, from the catalogue, unchanged. Its scan (80 MSps,
         retuned live across the band) finds F4 first, then the channels beside it. In
         real time it found no video: its video thread, too slow on the emulated
         cores, drops what it falls behind on (to stay live), and each candidate's
         check saw 0 fields. A capture of F4, demodulated by hand in the device, has
         its sync every 1,280 samples (64 us). With the SDR's clock slowed (`run
         --sdr-speed 0.05`, the property `sdr-speed`) the check found video (10 fields,
         horizontal lock 993) and the app shows the picture: the bars as luma on the
         amber panel, the box moving, "Lock". Closed, FlipCTL gives the chip back to
         Wi-Fi, whose scan finds the four networks again.
       - Not tried: SoapyBirria (Flipper OS has no SoapySDR), the main branch's events
         (no library of that branch built for the device), the program's source
         faults (8, 9) and their gap markers, which the model never has.
     - **Given back.** FlipCTL's release powers the chip off and on with its drivers
       loaded again; mt7921u binds at once and brings its firmware and interface up in
       its own time, then NetworkManager takes the interface. An rfkill block before
       that is done waited for it (13 s here), the chip still on USB 3 s after, as
       FlipCTL's comments warn of on the device. In a boot where `rfkill block wlan`
       had been run by hand, each returned chip's new killswitch (its phy's) came up
       blocked and NetworkManager kept the interface "unavailable", even after
       `rfkill unblock wlan` and `nmcli radio wifi on`; why, not found. Without that,
       the chip is back "disconnected" within the check's wait.
     - **Checked.** linux_check runs it as an app would (`scripts/sdr_read.py`, sent
       in through passt's gateway with the library, which `scripts/fetch_birriasdr.py`
       fetches once): FlipCTL's claim; `birria_burst`'s patch, 0x84 at burst 3 and the
       chip at a new address; reads at 40, 10 and 80 MSps, the carriers within 1.5 dB
       of their levels, state 2; a recovering read cancelled, no gap, state 3; the
       chip back, NetworkManager's, disconnected. About 28 s, the rfkill cycle after
       it unchanged. The regression passes: the smoke test (41 s) and MaskROM
       (16 s), linux_check (402 s, with these checks) and its U-Boot run (263 s).

136. **The LoRa module: its own RP2350 on the GPIO header's USB, an SX1262, and a mesh
     to talk to.** The Kickstarter (its pictures of the module's parts), Flipper's docs
     and the press give the module as a GPIO module: an RP2350 of its own with a Semtech
     SX1262 (863-928 MHz, up to +28 dBm, a switchable LNA), for MeshCore, Meshtastic
     and Reticulum. Flipper's Wi-Fi page says the GPIO header's USB 2.0 is the USB 2.0
     lanes of the SL6341 hub's port 1, whose USB 3.0 lanes the MT7921 takes. The
     module's firmware, and so what Linux sees of it, is not published.
     - **The emulated module** (`run --lora`): a second RP2350, CPU cluster 3, with its
       own flash (`devices/NAME/lora-flash.bin`) and OTP (`lora-otp.bin`: its chip ID
       made at the first run and kept, and Meshtastic's MAC and node number with it).
       It sits on the hub's USB 2.0 port 1 (`1-1.1`), which the hub now has. Until
       Flipper's firmware is published it runs Meshtastic 2.7.26's build for the Pico 2
       (`scripts/fetch_lora.py`, pinned by SHA-256), wired as that build expects
       Waveshare's SX1262 board. Flipper OS finds `2e8a:000f` (Raspberry Pi Pico 2),
       and `cdc_acm` makes it `ttyACM0`, with Meshtastic's serial API on it.
     - **Its USB** (`fo_usb_dev.c`): a QEMU USB device whose transfers become
       transactions on the RP2350's controller. It follows `usb_host.c`'s rules turned
       round: the chip's CPU goes first, 20 us between transactions, a NAK tried
       again after 50 us, an idle IN endpoint polled less and less often.
       - QEMU's xHCI wants SET_ADDRESS answered at once. It is, and the request is
         then passed to the chip behind it.
       - Like usb-host it is a host's device, so interrupt transfers wait too.
       - Its endpoints come from the configuration descriptor as it goes past.
     - **Its radio** (`sx1262.c`), on the RP2350's SPI1 (QEMU's PL022; the RP2350 now
       has SPI0 and SPI1), NSS on GP3, BUSY GP2, DIO1 GP20, NRESET GP15:
       - the SX1262's commands as RadioLib sends them;
       - its version string ("SX1261 V2D 2D02", which an SX1262 reads too), its
         registers and buffer;
       - its IRQs on DIO1, and BUSY;
       - TX that takes the time on air of Semtech's formula; RX, single and
         continuous; CAD; RSSI and packet status.
       Its "air" is a chardev that carries one JSON line per packet
       (`devices/NAME/lora-air.sock`).
     - **What the RP2350 model needed.** Each is something Flipper's MCU firmware
       never does:
       - a second chip: a `cluster-id` property, its RAM blocks named by it (QEMU
         wants the names unique), its UARTs kept off QEMU's serial ports, and 12 CPUs
         for the machine (TCG makes room for that many threads);
       - narrow reads of SIO: the SDK's `get_core_num()` reads CPUID through a
         non-volatile pointer, GCC makes that an LDRSB, and the read faulted (a
         precise bus fault in `malloc`'s lock);
       - each core's SIO_IRQ_FIFO and SIO_IRQ_BELL: FreeRTOS's SMP port wakes the
         other core through them. Without them, arduino-pico's
         `__freertos_idle_other_core()` waited forever before the first flash write;
       - PIO: arduino-pico runs a cycle counter on PIO2 (`jmp x--` to itself, at 150
         MHz). The model stepped it one instruction at a time in the main loop and
         starved everything else. A machine counting down to itself is now brought to
         the present at once, and its block's timer waits for the count to end;
       - the chip's own reset (its watchdog's, which the SDK's reboot uses, and
         SYSRESETREQ). The MCU's resets the whole Flipper, as it should. A module's
         now resets that chip alone, its NVICs and SysTicks with it, in the main loop
         with the CPUs paused. Meshtastic reboots to take a new region, and before
         this the reboot took Linux down with it;
       - `where` names the module's cores (10 and 11) from its firmware's ELF.
     - **The air** (`scripts/lora_air.py`) connects to each `--lora` device and relays
       what one sends to the others. It prints each packet; for Meshtastic's, who sent
       what to whom (decrypted with LongFast's key: AES-CTR; AES, CCM and X25519 are
       in pure Python here). A small mesh is on the air too:
       - "Emulator Bot": its node info and its position (Greenwich), an answer to
         each text, an ack to one sent to it;
       - "Emulator Repeater": it floods what a module broadcasts, after the packet's
         time on air and a backoff (a sender cannot hear while it sends), and that is
         the sender's implicit ack.
     - **Direct messages are PKI's.** The module refused the first direct message to
       the bot with routing error 39. Its log has the reason: "Unknown public key for
       destination node 0x%08x (portnum %d), refusing to send legacy DM". On receive it
       has "Rejecting legacy DM" for one sent with the channel's key. Meshtastic 2.7
       sends direct messages with PKI alone, so the mesh now does PKI too:
       - each of its nodes has an X25519 key pair, fixed (a hash of its name), and
         its node info carries the public key;
       - the bot learns a module's key from that module's node info. A direct
         message it cannot open (the sender's key not known) gets the NAK that a
         node's `ReliableRouter` sends, `PKI_UNKNOWN_PUBKEY`. On that NAK the module
         sends its node info ("PKI decrypt failure, send a NodeInfo", under the short
         60 s hold), and its client sends the message again (`lora_mesh.py` does,
         once);
       - the message's key is SHA-256 of X25519's secret, for AES-256-CCM (8-byte
         tag). The nonce is the packet's id, an extra nonce over the id's high
         half, and the sender (CryptoEngine's `initNonce`); the tag and the extra
         nonce follow the ciphertext, and the channel byte is 0;
       - acks stay on the channel's key, as Meshtastic's are.
       Each primitive matches its published vectors (FIPS-197's AES-256, RFC 3610's
       CCM, RFC 7748's X25519), and the firmware agrees: the bot opened the module's
       message, and the module accepted the bot's answer.
     - **A node's info after a reboot.** After rebooting to take its region, the module
       held its node info back for 10 minutes. Its log said "Skip send NodeInfo since
       we sent it <600s ago", yet it had sent none in that boot. Its source at the
       pinned tag (`TransmitHistory.cpp`, `NodeInfoModule.cpp`) explains it:
       - its transmit history (`transmit_history.dat`, in its flash) records when it
         last sent each kind of packet. With no clock (no GPS, no RTC) it records the
         second of its uptime;
       - after a reboot, an entry close to the present uptime counts as just sent.
         The entry here was its first boot's, made while it had no region, so that
         packet never went on the air;
       - every path to sending its node info goes through that 10-minute hold, except
         the one after a `PKI_UNKNOWN_PUBKEY` NAK, which holds 60 s.
       Meshtastic's apps give a node the time when they connect (AdminMessage
       `set_time_only`). With a clock the module ignores those uptime entries, and a
       rebooted module announces itself 33 s after boot. `lora_mesh.py` and the app
       give it the time too. This is the firmware's own behaviour, the same on the
       device; the emulation has nothing to do with it.
     - **From Flipper OS.** `scripts/lora_mesh.py` speaks Meshtastic's serial API with
       the standard library alone (`info`, `region`, `send`, `listen`).
       `examples/mesh-chat.fap.py` is a FlipCTL app on the same API: the channel's
       texts, a message sent, the nodes heard, the region set. On the device it is
       for the module only as long as Flipper's firmware speaks that API, and Flipper
       has not said.
     - **Seen.**
       - From Flipper OS, `lora_mesh.py send 'hello from the emulated Flipper'`: the
         module sent it at 869.525 MHz, SF11, 250 kHz (EU_868's LongFast), the
         repeater flooded it, and the bot answered. Flipper OS printed `text
         !e7e70001 > ^all Emulator Bot heard: hello from the emulated Flipper`.
       - The module relays the mesh's packets, as a Meshtastic client does.
       - `region EU_868` reboots the module alone (its USB gone and back, `ttyACM0`
         again) with Linux up throughout, and its node number is the same after.
       - `examples/mesh-chat.fap.py` on the panel (FlipCTL's, on the Python Runtime)
         showed "LongFast on EU_868". Send's "Anyone on the mesh?" went out, marked
         "..." until the repeater's flood came back as its ack, and the bot's answer
         followed. FlipCTL runs as the user with `dialout` among its unit's groups,
         so its apps can open `ttyACM0`. A shell's user is not in `dialout`, hence
         `sudo` for `lora_mesh.py`.
       - flipctl's `wrap()` measures the font of the Log view (HaxrCorp 4090). A
         Detail view's text rows are Busy9px, about half again as wide, so a long
         line wrapped by it still ran off the panel. The chat is a Log.
       - Two Flipper Ones on one air (`lora_air.py -n app1 -n lora2`): what one's app
         sent, the other's `lora_mesh.py listen` printed. A direct message between
         them followed Meshtastic's key exchange between two of its own firmwares.
         The receiver had not heard the sender's key and NAKed `PKI_UNKNOWN_PUBKEY`.
         The sender's module sent its node info, `lora_mesh.py` sent the message
         again, and it arrived and was acked.
     - **Not yet:**
       - MeshCore and Reticulum: neither publishes a build for this RP2350 and
         SX1262 (MeshCore's would be built with PlatformIO);
       - Flipper's own firmware for the module;
       - the module's I2C (GPS, sensors), and its power from the header.
       The module's two cores take about one and a half host cores while it runs,
       busy or not; why, not yet looked into.
     - **Checked.** `linux_check --lora` (about 210 s) checks:
       - the module's USB (`1-1.1`, `2e8a:000f`, `ttyACM0`), and a new node with no
         region;
       - `region EU_868`: the module reboots alone, Linux stays up, and the node is
         the same;
       - a text to the channel, out at 869.525 MHz, SF11, 250 kHz, with the
         repeater's flood (its implicit ack) and the bot's answer;
       - a direct message with PKI, its ack and the answer.
       The regression passes, with this check now part of it: the smoke test
       (41 s), MaskROM (16 s), linux_check (406 s), its U-Boot run (259 s) and
       its LoRa run (210 s).

137. **The modem's DIAG port, and a network to fill it: toward a detector of cell-site
     simulators.** EFF's Rayhunter finds IMSI catchers from a Qualcomm modem's DIAG logs,
     the RRC and NAS messages the modem hears and sends. It runs inside cheap hotspots'
     modems, on `/dev/diag`. The Flipper One's RM520N-GL gives DIAG to Linux as its USB
     interface 0 (`ttyUSB0`), beside QMI, AT and GNSS, so a Flipper app can see more than
     a hotspot does. What such an app needs of the emulated modem is now there.
     - **DIAG** (`rm520n.c`), as the module's firmware serves it:
       - frames as Qualcomm's: the command and its payload, a CRC-16/X-25 after them
         (little-endian), 0x7E and 0x7D escaped, a 0x7E after each;
       - 0x00, the version: 55 bytes, as ModemManager's libqcdm reads it
         (`DMCmdVersionInfoRsp`), and SCAT; 0x7C, the build's ID
         (`RM520NGLAAR03A07M4G`, AT+CGMR's); 0x1D, the time;
       - 0x73, the log masks: each equipment ID's items (the LTE one, 0xB, holds
         NR's codes too, 0xB800-0xB9FF), a mask set, got, all cleared;
       - 0x7D, F3 messages' masks, and 0x60, 0x81, 0x82, events' (neither is ever
         sent); anything else gets 0x13 and the request back, as the firmware's
         `diag_send_error_rsp`;
       - log packets (0x10) for the codes whose bits are set, stamped with the
         modem's time (GPS time, 1.25 ms ticks since 1980-01-06). Frames wait whole
         for the host (1024 of them, then the oldest goes).
       The strings and ranges are choices: what a real SDX62 answers is not published.
     - **ModemManager leaves the port alone.** The research had it holding the port
       open, so that an app would need a udev rule first. Its source says otherwise for
       this modem: the Quectel plugin's udev rules tag interface 0 as QCDM, but the
       plugin does not require QCDM, so `probe_qcdm()` marks the port "QCDM capable but
       ignored" without sending a byte (`mm-port-probe.c`). The emulator agrees: no
       DIAG command reaches the model before a client's. `ttyUSB0` is `root:dialout`,
       and FlipCTL's apps have `dialout`, so an app can read DIAG without root.
     - **The cell's air**: an `air` chardev on the modem (the launcher's
       `devices/NAME/cell-air.sock` with `--modem`), JSON lines.
       - From the air: a log packet (`{"log": {"code", "body"}}`), sent to DIAG's
         host if its code is on; and the cell the modem is on
         (`{"cell": {...}}`: PLMN, TAC, cell identity, PCI, EARFCN, NR's channel,
         signal). QMI's and AT's answers give that cell from then on: the model's
         constants became its state, the band now the EARFCN's.
       - To the air: the modem's IMSI and IMEI as it connects, and whether DIAG logs
         anything, then again as the masks change.
     - **`scripts/cell_air.py`** plays the network and the modem's side of it (the
       standard library alone):
       - LTE's RRC in UPER, as TS 36.331 has them (Rayhunter's copy of its ASN.1,
         Rel-17): MIB, SIB1, SystemInformation (SIB3, SIB7), Paging,
         RRCConnectionRequest, Setup and SetupComplete, DL and ULInformationTransfer,
         SecurityModeCommand and Complete, RRCConnectionRelease and its redirects;
       - EMM and ESM (TS 24.301): attach, TAU, identity, authentication, security
         mode, rejects, EMM information; protected as sent once NAS security is on
         (a MAC, the COUNT, ciphered unless EEA0);
       - logged as the firmware logs them: LTE RRC OTA (0xB0C0) in version 26,
         which both Rayhunter and SCAT parse; NAS in the clear (0xB0EC/0xB0ED,
         0xB0E2/0xB0E3) even when it went ciphered, and as sent (0xB0EA/0xB0EB);
       - eleven scenarios: an attach, a commute (five cells, TAUs), an IMSI asked
         for as networks ask, an IMSI catcher (its own TAC, SIB2 alone scheduled, an
         Identity Request before any authentication, a TAU Reject), a flood of
         rejects (TAU Reject #9, then attaches by IMSI, unasked, rejected), releases
         redirecting to GERAN and to UTRA, SIB priorities that put GERAN above LTE,
         null ciphering (EEA0, NAS's and RRC's), paging by the modem's IMSI,
         roaming. Each says what Rayhunter 0.13 makes of it (`--list`);
       - a scenario keeps its own clock (its steps' sum): the radio's frame numbers,
         and so its bytes, are the same however it is played;
       - `--qmdl FILE` writes the log packets as a QMDL file, with no emulator.
     - **Rayhunter, as the judge.** Its check tool, built from EFF's v0.13.0
       (`cargo build -p rayhunter-check`), decodes every RRC and plain NAS message
       (`telcom-parser`, `pycrate-rs`); it skips only the "as sent" logs, which it
       never asks a modem for. Its verdicts: the attach and the commute, nothing; the
       IMSI asked for as networks ask, an informational event; the catcher, Low
       ("UE PLMN: Unknown": it knows the home PLMN only on its hotspots, and would say
       High then) and an incomplete SIB, informational; the flood of rejects,
       nothing but informational events, since no Identity Request came; the 2G
       redirect, High; the 3G one, informational; the SIB priorities, High; the null
       cipher, High twice; the IMSI paging, nothing; roaming, Low. The flood of
       rejects and the paging are what a better detector should catch.
     - **From Flipper OS.** `scripts/modem_diag.py` (the standard library alone):
       `info` (version, build, ranges), and `capture`: the masks set (Rayhunter's 17
       codes unless told), a line per packet, a QMDL kept, the masks cleared after.
       - `info`: `version Jan 14 2025 09:27:12 SDX62`, `build RM520NGLAAR03A07M4G`,
         `ranges 1:0x847 4:0xff7 5:0xff7 7:0xb5e a:0x392 b:0x9ff d:0x207`.
       - A capture while `cell_air.py` played the catcher, the 2G redirect and the
         null cipher: 77 packets. Rayhunter's check on it, as on the offline QMDL:
         Low, High, High, High.
       - After the commute, `qmicli --nas-get-cell-location-info`: TAC 10785, cell
         0x1a2d07, EARFCN 3050 (band 7), PCI 305, the commute's last cell.
     - **Checked.** `linux_check --uboot` (its modem's checks) now also:
       - `modem_diag.py info`, and no DIAG command before it (ModemManager's none);
       - a capture with Rayhunter's mask while the catcher, the 2G redirect, the null
         cipher and the commute play: 114 packets, each as played (the bodies equal,
         the timestamps aside), and no other;
       - Rayhunter's verdicts on that capture, when `RAYHUNTER_CHECK` names its check
         tool;
       - QMI's cell after.
       The regression passes: the smoke test (42 s), MaskROM (16 s),
       linux_check (398 s), its U-Boot run (348 s, with the DIAG checks) and its
       LoRa run (209 s).
     - **Not yet:**
       - NR: its RRC (0xB821) and 5GS NAS (0xB80A ...), and a 5G SA catcher, which
         Rayhunter cannot see at all;
       - measurement and cell logs (LTE ML1's 0xB17F, 0xB180, 0xB193; 0xB0C2);
       - QMI's indications (Network Reject, serving system) and AT's +CEREG as the
         cell moves; WCDMA, the 3G redirect's other end;
       - the app: its capture beneath Rayhunter's library, and detections past it.
       Which log versions a real SDX62 sends is still unknown; a capture from an
       RM520N-GL on any Linux PC would settle it.

138. **5G standalone on the cell's air; Rayhunter itself on the emulated Flipper One.**
     Rayhunter now runs on the emulated Flipper One. The port is a fork of EFF's Rayhunter
     (GPL-3.0, so in a repository of its own, beside this BSD one), and this emulator is
     where it was written and tried. What the emulator showed along the way, and the 5G
     it needed next:
     - **The port, as the emulator saw it.** Its daemon (aarch64, static, musl: rust-lld
       links it, no C cross-compiler) reads the RM520N-GL's DIAG on ttyUSB0 as
       `modem_diag.py` does, HDLC frames on a raw tty, which Rayhunter's own reader
       (`/dev/diag`'s containers) never had. On the emulated device:
       - every scenario's warnings are the ones `rayhunter-check` gives the same
         capture; with the SIM's home PLMN known (ModemManager's `OperatorIdentifier`
         over D-Bus: it holds the AT ports with TIOCEXCL, so `AT+CRSM` isn't for
         anyone else to send), the catcher on the home network's PLMN is High;
       - its GNSS through ModemManager's Location interface (`gps-raw`, set up as
         root): a fix about ten seconds in, at `run --gnss`'s place;
       - the modem's USB taken away and given back (its device's `authorized` in
         sysfs, as a reset re-enumerates it): the port opened again ten seconds after,
         the recording going on. ModemManager won't turn the GNSS on again then: the
         module's session from before answers `+QGPS=1` with error 504 ("session is
         ongoing"), which its Quectel code takes as a failure. On a real module, a
         reset of the USB alone would do the same; a reset of the module ends it;
       - installed as a systemd service, with an app on FlipCTL's panel (Python): the
         Python Runtime takes some 13 s to its first frame, and FlipCTL gives the panel
         back after 10 s with nothing drawn; `app open` brings it to the front then;
       - two heuristics past Rayhunter's: rejects whose cause bars the SIM or gives
         its IMSI up (the reject flood: Medium twice), and paging by the SIM's own IMSI
         (ModemManager shows the IMSI to the device's user: High).
     - **NR on the air.** `scripts/cell_air.py` plays 5G standalone too:
       - NR's RRC in UPER as TS 38.331 v16.5.0 has it (the ASN.1 hampi extracted from
         the specification): MIB; SIB1 (PLMN, TAC, NR cell identity; a real gNB's
         scheduling SIB2 to SIB4, a stranger's nothing); RRCSetupRequest, RRCSetup
         and RRCSetupComplete; DL and ULInformationTransfer; SecurityModeCommand
         and Complete; RRCRelease, redirecting to NR or E-UTRA;
       - 5GMM (TS 24.501): registration (by 5G-GUTI, or by SUCI: concealed, ECIES
         profile A, or the null scheme with the MSIN in the clear), identity,
         authentication, security mode, rejects; protected as sent once NAS security
         is on;
       - logged as SCAT reads them: NR RRC OTA (0xB821) in version 0x1a, its header
         the cell's PCI, NR-CGI (cell identity above the PLMN) and NR-ARFCN; 5GMM in
         the clear (0xB80A in, 0xB80B out: a version, 24.501's, the message);
       - five scenarios: `nr-attach`; `nr-catcher` (a stranger's gNB asks the SUCI
         before any authentication, then rejects the registration with #27, N1 mode
         not allowed: the modem turns its 5G off, to LTE); `nr-redirect` (released to
         the LTE catcher's EARFCN); `nr-null-cipher` (NEA0, NAS's and AS's);
         `nr-suci-null`. Rayhunter 0.13 reads no NR: of these it sees only the LTE
         catcher `nr-redirect` hands the modem to;
       - checked against an independent decoder: hampi's code generated from the same
         ASN.1 (the port's `telcom-parser`) decodes every NR message the scenarios
         send, and gives back what was put in (the TAC, the algorithms, the redirect's
         EARFCN). The eleven LTE scenarios' packets are unchanged, byte for byte.
     - `modem_diag.py` names NR's channels and 5GMM's messages (`--codes all`):
       played live, 25 NR RRC packets and 11 5GMM ones, "Registration Reject #27",
       "Security Mode Command NEA0 NIA2" among them.
     - **Checked.** `linux_check --uboot`'s capture also plays `nr-catcher`: its NR RRC
       packets come through the modem's DIAG as played, among the others; Rayhunter's
       verdicts unchanged. PASS (355 s).
     - **Not yet:** the modem's QMI and AT answers stay LTE's while a scenario is on NR;
       NR's SIB2 to SIB5 (its reselection priorities, a downgrade's other way); a long
       NR message in segments (0xB821's newer versions split them); paging on NR.

139. **The device on a journey: its GNSS moved by the air; two scenarios for a cell map.**
     The Rayhunter port keeps a map of the cells it hears, across recordings: each cell's
     identity (its SIB1's PLMN, TAC and cell identity), the radio it came on (the RRC
     log's PCI and channel) and where the device was (the modem's GNSS, through
     ModemManager). A cell-site simulator shows against it: a cell never heard in a place
     the device knows, with a TAC of its own; a real cell's identity on another radio, or
     heard where it never was. Testing the last needs the device to move:
     - **The air moves the GNSS.** `{"gnss": {"lat": D, "lon": D, "alt": D}}` on the
       modem's air (`cell-air.sock`) puts its receiver there from then on: its NMEA fixes
       are there the next second (`alt` optional, numbers only, in range). `cell_air.py`'s
       scenarios move with `go(place)`, which waits 40 s after: ModemManager reads the
       receiver's NMEA every 30 s (its GPS refresh rate), so a position is only its own
       that long after the move.
     - **Two scenarios.** `clone`: the home cell heard three times, then a catcher that
       copies its identity (PLMN 001-01, ECI 0x1a2b03) on a PCI, EARFCN and TAC of its
       own (37, 1650, 4242), and asks the IMSI before any authentication. `far`: at home
       (Paris), the home cell heard three times; then 390 km away (Lyon), a cell with the
       home cell's very identity, radio and TAC; then home again. Rayhunter 0.13 sees the
       clone's IMSI request (it can't see the copy) and nothing of the journey. The
       eleven earlier LTE scenarios' packets are unchanged.
     - **What the port made of them,** on the emulated Flipper One, its map seeded with
       five days around its GNSS position (as a device that has lived there a week would
       have it: the home cell and two of the street's): the catcher's cell, Medium ("never
       heard before, in a place this device has been on 5 days, and in a tracking area
       never heard there"); the clone, High (the home cell's identity "on another radio
       (it was always PCI 101 on EARFCN 1850)", and in another tracking area); the far
       one, Medium ("heard 394 km from wherever it was heard before"). The home cells
       themselves, at home: nothing. The map, saved every 30 s, had the home cell's two
       places afterwards: Paris (16 sightings) and Lyon (1).
     - **Checked.** The regression passes: the smoke test (42 s), MaskROM (16 s),
       linux_check (425 s), its U-Boot run (350 s) and its LoRa run (205 s).

140. **The modem measures its cell.** Each time a scenario's modem camps on an LTE cell,
     `cell_air.py` now logs its serving cell measurement as the firmware does: LTE ML1's
     serving cell measurement and evaluation (0xB17F) in version 5, as SCAT and Rayhunter
     read it (the EARFCN, PCI, RSRP measured and averaged, RSRQ, RSSI, each in
     sixteenths of a dB above its floor), at the cell's RSRP: the home cell's -78 dBm,
     the street's -84 to -91, the catcher's -52. The encoding was checked against
     Rayhunter's own parser (its test vectors read field by field, the emulator's
     decoded back to EARFCN 1650, PCI 37, -52 dBm).
     - **What it's for.** A cell-site simulator works near its target, louder than the
       network's cells there. The Rayhunter port's cell map keeps the loudest cell ever
       measured in each place, and a cell not yet known that is 15 dB or more above it
       is Medium: on the emulated device (its map seeded with five days at home, the
       loudest -78 dBm), the catcher's cell, "26 dB louder than any cell ever measured
       around this place", beside its "never heard before" and Rayhunter's own High.
     - **Checked.** `linux_check --uboot`: its DIAG capture's packets as played, the
       measurements among them (0xB17F is among Rayhunter's codes); Rayhunter 0.13's
       verdicts unchanged (it parses the log, and no heuristic of its reads it). PASS
       (345 s).

141. **NR's reselection priorities on the air.** A real gNB of `cell_air.py`'s now
     broadcasts SystemInformation after its SIB1: SIB2 (its own frequency's reselection
     priority, 7) and SIB5 (the home LTE carrier, EARFCN 1850, at 5), in UPER as TS
     38.331 v16.5.0 has them; hampi's decoder gives the priorities and EARFCNs back.
     - A new scenario, `nr-sib-priority`: a stranger's gNB whose SIB2 gives its own
       frequency priority 2 and whose SIB5 gives the LTE catcher's EARFCN (1650) priority
       7, the 5G counterpart of `sib-priority`; the modem reselects to the LTE catcher,
       which asks its IMSI. Rayhunter 0.13 sees the LTE catcher alone. The Rayhunter
       port's *5G SIB Downgrade* takes the gNB for what it is: Medium ("gives LTE
       (EARFCN 1650) reselection priority 7, above its own frequency's 2"); on
       `nr-attach`, with the home gNB's SIB2 and SIB5, nothing.
     - **Checked.** `linux_check --uboot` (its capture plays `nr-catcher`, whose home gNB
       now sends these): PASS (344 s).

142. **SMS on the air: a silent one, and commands for the SIM card.** `cell_air.py`
     delivers SMS to the modem as networks do in NAS: LTE's SMS over SGs (EMM's DOWNLINK
     and UPLINK NAS TRANSPORT) and 5G's SMS over NAS (5GMM's DL and UL NAS TRANSPORT,
     payload type SMS), TS 24.011's CP and RP layers around TS 23.040's SMS-DELIVER. The
     idle modem is paged by its S-TMSI (on NR its 5G-S-TMSI, in NR's PCCH Paging), sends
     its Service Request (LTE's with its own security header; 5G's for mobile terminated
     services, integrity protected), AS security; then the SMS, the modem's CP-ACK and
     RP-ACK, the network's CP-ACK, the release.
     - Scenarios: `silent-sms` (an ordinary SMS from a friend, then an empty one of Type
       0, TP-PID 0x40), `nr-silent-sms` (the same on 5G), `sim-ota` ((U)SIM data
       download, 8-bit, class 2, a TS 31.115 command packet: a carrier's, secured; then a
       stranger's with no security at all, as the Simjacker attacks sent theirs).
     - pycrate decodes them as written: the transports, CP-DATA, RP-DATA, the
       SMS-DELIVER's sender, SMSC, TP-PID, TP-DCS and timestamp, the OTA packet's CPL,
       CHL, SPI, KIc, KID and TAR, the Service Requests. (5G's had its ngKSI and service
       type the wrong way round until pycrate said so: TS 24.501 puts the half octet
       listed first in bits 4-1.)
     - Rayhunter 0.13 reads no SMS: nothing. The Rayhunter port's *Silent SMS* and *SIM
       OTA SMS*, on the emulated Flipper One: the friend's SMS, nothing; a silent one over
       LTE and over 5G, Medium each; the secured OTA command, Low; the unsecured one,
       Medium. The port's daemon there also showed two messages upstream's logs at every
       start and stop (a set-mask answer's echo left unread; an entry closed before its
       last size was written), fixed in the port.
     - The model doesn't take these SMS itself: ModemManager sees none (no QMI WMS, no
       +CMTI yet).
     - **Checked.** The 19 scenarios from before give the same bytes as before (DIAG's
       timestamps held at 0), so `linux_check`'s captures play as they did.

143. **The network asking where the modem is.** `cell_air.py` plays a location server's
     requests in LPP (TS 37.355, UPER) as networks carry them: on LTE in EMM's DOWNLINK
     and UPLINK GENERIC NAS TRANSPORT (its container type LPP, the server's routing
     identifier in the additional information), on 5G in 5GMM's DL and UL NAS TRANSPORT
     (payload type LPP, the LMF's routing information). The idle modem is woken (paged,
     its Service Request: now `Play.wake()`, which the SMS use too); the server asks its
     capabilities (A-GNSS), the modem gives them (its shapes of location); the server
     asks its location, an estimate required, by A-GNSS (GPS, Galileo, GLONASS, BeiDou);
     the modem answers with its GNSS fix, a point and its circle of uncertainty (TS
     23.032: 9.5 m).
     - Scenarios: `location-request` (on LTE, once), `nr-location-request` (on 5G, every
       8 s without end: the first two answers).
     - pycrate decodes each LPP message as written and encodes it back the same (Paris,
       and a point south and west for the signs), and the NAS messages around them.
     - Rayhunter 0.13 reads no LPP: nothing. The Rayhunter port's *Location Request*,
       on the emulated Flipper One: the request (Medium: "its position, by A-GNSS, every
       8 s without end") and the modem's answer (Medium: "48.85825, 2.29449, within 9
       m"), over LTE and over 5G.
     - **Checked.** The 22 scenarios from before give the same bytes as before (DIAG's
       timestamps held at 0), the SMS ones through `Play.wake()` included.

144. **A location server asking by SMS (SUPL INIT).** A location server may ask over the
     internet instead (OMA's SUPL): its SUPL INIT comes by SMS to the phone's SUPL client
     (port 7275), the session after it over TLS, which the modem's DIAG logs don't carry.
     `cell_air.py` encodes a SUPL INIT (ULP 2.0, UPER: the SLP's session and IPv4
     address, A-GPS SET based, its user's privacy overridden, proxy mode) and sends it
     as 8-bit data to that port (the UDH's 16-bit application port addressing). The
     scenario `supl-init`: the idle modem woken, the SMS, its acknowledgements.
     - pycrate's ULP decodes it as written and encodes it back the same; its TPDU
       decodes with the port addressing.
     - Rayhunter 0.13 reads no SMS: nothing. The Rayhunter port's *Location Request*, on
       the emulated Flipper One: High ("a location server (10.0.0.42) asked by SMS ...
       by A-GPS, its user's privacy overridden").
     - **Checked.** The 24 scenarios from before give the same bytes as before.

145. **NR's serving cell measured.** `cell_air.py` logs NR ML1's measurement database
     update (0xB97F, version 2.9, as SCAT's `parse_nr_ml1_meas_db_update` reads it) each
     time the modem camps on an NR cell, as LTE's ML1 serving cell measurement (0xB17F,
     log 140) on LTE's: one layer, its NR-ARFCN, its serving cell's PCI and RSRP (two
     receive chains', in Q7), the cell in its list with its RSRP and RSRQ. SCAT's own
     parser (its modules loaded alone, the packages they import but this parse doesn't
     use stubbed) reads it back: NR-ARFCN 636666, PCI 501, RSRP -82.00/-84.00, RSRQ
     -11.00. `modem_diag.py` names and describes it ("NR ML1 meas v2.9 NR-ARFCN 636666
     PCI 501 RSRP -82.0 dBm") and turns it on with its other codes.
     - The Rayhunter port reads it (versions 2.7 to 3.0) and gives its cell map 5G's
       loudness: on the emulated Flipper One, with a fresh map of home, `nr-catcher`'s
       gNB is "23 dB louder than any cell ever measured around" (Medium), beside its
       other warnings. Testing it showed a fault of the map's, fixed there: a catcher's
       measurement had raised the place's loudest to its own -52 dBm, and its TAC become
       the place's; a cell now sets a place's norms once heard there on three days.
     - **Checked.** The LTE scenarios give the same bytes as before; the NR ones a log
       more each. `linux_check --uboot` (its capture plays `nr-catcher`): PASS (347 s).

146. **A downgrade aimed at one modem: a release's priorities.** `cell_air.py`'s releases
     can give the modem reselection priorities of its own, which replace the broadcast
     ones until T320 runs out: LTE's RRCConnectionRelease its
     `idleModeMobilityControlInfo` (E-UTRA's, GERAN's, UTRA FDD's frequencies, each its
     priority; T320), NR's RRCRelease its `cellReselectionPriorities` (E-UTRA's and
     NR's) and its `deprioritisationReq` (its frequency or all of NR, for up to 30
     minutes).
     - Scenarios: `release-priority` (the LTE catcher releases the modem with GERAN's
       ARFCN 871 at 7 and its own frequency at 1, for three hours; the modem has no GSM
       and goes home), `nr-release-priority` (the stranger's gNB gives the LTE catcher's
       EARFCN 7 and its own NR frequency 1, for an hour, and deprioritises all of NR for
       30 minutes; the LTE catcher asks the IMSI).
     - pycrate decodes the releases as written and encodes them back the same.
     - Rayhunter 0.13 reads a release's redirect alone: nothing of these (the LTE
       catcher's tail, as before). The Rayhunter port's *Release Priority Downgrade*, on
       the emulated Flipper One: High for LTE's 2G, Medium for 5G's.
     - **Checked.** The 25 scenarios from before give the same bytes as before.

147. **A reject that ranks all of LTE lowest.** LTE's RRCConnectionReject can carry a
     deprioritisation (its v1130 IEs' `deprioritisationReq-r11`, through the v8a0 and
     v1020 IEs): its frequency, or all of E-UTRA, ranked lowest for up to 30 minutes,
     which sends a phone to 3G or 2G where there are any. `cell_air.py` encodes it
     (`connection_reject()`), and the scenario `reject-deprioritise` has the LTE
     catcher reject the modem's connection so, all of E-UTRA for 30 minutes; the modem
     goes home. pycrate decodes it as written and encodes it back the same.
     - Rayhunter 0.13: nothing. The Rayhunter port's *Release Priority Downgrade*, on
       the emulated Flipper One: Medium ("ranked all of LTE lowest for 30 min").
     - **Checked.** The 27 scenarios from before give the same bytes as before.

148. **5G standalone, as ModemManager sees it.** On an NR cell alone, the model answered
     as the LTE cell it had started on; and it sent no NAS indications, so ModemManager
     kept what it had read when it started (its signal too, once read on a cell gone).
     Now the air's cell can be NR's alone (`{"cell": {"rat": "nr", "nci", "pci", "tac",
     "nr_arfcn", "nr_rsrp", "nr_rsrq", "nr_snr"}}`, which `cell_air.py`'s NR camps send;
     its LTE camps `"rat": "lte"`, with the home NR leg's signal if they have one).
     - QMI's NAS answers it, by libqmi's TLV numbers (an indication's NR5G ones apart
       from the answer's): System Info, LTE's service none and NR5G's available (its
       service status; its system info: PS alone, its cell, its network, its TAC; its
       24-bit TAC); Serving System's radio interface NR5G (0x0C); Signal Info, NR5G's
       alone; Cell Location Info, its NR5G cell (PLMN, TAC, NCI, PCI, RSRQ, RSRP, SNR)
       and NR-ARFCN.
     - Register Indications is kept per client (Serving System Events, System Info,
       Signal Info), and as the air moves the cell each client has its indications.
       ModemManager registers for System Info and Signal Info, and follows: on
       `nr-attach`'s gNB "registered home FlipperOneEmu 5gnr", its cell info the NR cell
       (TAC 2A1F, NCI 1A2B0301, PCI 501, NR-ARFCN 636666, RSRP -82, RSRQ -11, SINR 15);
       back on LTE "lte,5gnr 78", its signal fresh again.
     - AT: `+QENG="servingcell"`'s NR5G-SA line as Quectel's manual has it (on the home
       gNB: `"NR5G-SA","TDD",001,01,1A2B0301,501,2A1F,636666,78,12,-82,-11,15,1,-`);
       `+COPS` access technology 11 on NR alone, 13 with EN-DC's NR cell, 7 for LTE
       alone (it had been 13 for any cell); `+QNWINFO` "TDD NR5G" and its band;
       `+C5GREG` registered on NR alone, `+CEREG`, `+CREG` and `+CGREG` on LTE;
       `+QRSRP`, `+QRSRQ` and `+QSINR`, NR5G's.
     - **Checked.** `linux_check`: PASS (420 s); `--uboot`: PASS (369 s): ModemManager at
       boot as before (LTE with its NR cell, 78 %), the DIAG capture (its 5G catcher
       now moving the model to NR and back), QMI's cell after the commute. The
       scenarios' bytes are unchanged.

149. **The models as sold: LPDDR5, and 4, 8 or 16 GB.** Flipper's campaign update of
     2026-11-30 ("RAM and UFS Upgrade Options") settles the DRAM the docs had left open:
     LPDDR5, 4 GB in the base model, and as upgrades during the campaign 8 GB, or 16 GB
     with a 128 GB UFS. The sbc-bench run of a rev. F0B0C1 in that project's results
     (`results/Xd38a.txt`, an 8 GB unit; RESEARCH.md has what it shows) agrees: its
     rails `vdd2_1v05_ddr_s3` and `vddq0v51_ddr_s0` are LPDDR5's VDD2H and VDDQ.
     - **The DDR blob's words** say LPDDR5 (type 9: its low bits in OS_REG2, its high
       ones in OS_REG3, of version 3), on the RK3576's two channels of 16 bits, of dies
       of 16 banks and 10 column bits; one rank to a channel up to 4 GiB and two from
       8 GiB, and the rows that make the size; three quarters of a power of two is a
       row_3_4 part (3, 6, 12 GiB). U-Boot 2026.10's `rockchip_sdram_size()`, which
       reads LPDDR5's bank bit as 16 banks where the other kinds' says 4, gives back
       every size from 384 MiB to 16 GiB, played over the words. They had said LPDDR4X
       on one channel and stopped at 4 GiB.
     - **Linux's DFI** takes them: type 9, both channels, 16 bits wide. Its
       `rockchip_ddr` PMU counts on the LPDDR5 path (which reads the DDR monitor's
       version first, 0 here) without an error; it counts 0, as the DDR monitor's
       counters are not modelled.
     - **The machine** takes `-m` as such a part (4G, 8G or 16G as sold, or another
       power of two from 512M, or 3/4 of one; the RK3576's DRAM port is 16 GiB from
       0x40000000, without a hole, so the ATAG's one bank covers it), and the UFS's size
       as `ufs-gb` (64, or 128): 15258 or 30517 allocation units of 4 MiB, LU 0 all but
       40 of them in the installer's scheme.
     - **`run --memory 8|16`** gives a device its model, which it keeps in
       `devices/NAME/model.json` (4 GB and 64 GB unless told, and for devices made
       before). A 4 GB and an 8 GB Flipper One differ only in their DRAM, so `--memory`
       moves a device between them; the 16 GB one's UFS is another size, so it is a
       device of its own from its start. `status` shows the model.
     - **On the 16 GB model:** U-Boot "DRAM: 16 GiB"; Linux all of it past TF-A's
       2 MiB (`[mem 0x0000000040200000-0x000000043fffffff]`); the UFS as its maker
       ships it one LU of 249995264 sectors (128.0 GB), and provisioned by the
       installer's scheme LU 0 of 249667584 (127.8 GB), which a usbplug's Loader mode
       gives as its storage 12.
     - **Against the update's figure** for Flipper OS's Basic profile, some 190 MB in
       use after its boot: build 2505's Minimal profile on the 4 GB model, after its
       automatic login, 324 MiB (`free`; MemTotal 4013872 kB, the kernel's "Memory:
       3988908K/4192256K available").
     - **Checked.** On the 16 GB model `linux_check --memory 16`: PASS (410 s);
       `--uboot --memory 16`: PASS (348 s); `--maskrom --memory 16`: PASS (15 s). On
       the 4 GB model as before: `linux_check` PASS (402 s), `--uboot` PASS (344 s),
       `--maskrom` PASS (16 s). The check takes `--memory` for its device's model.

150. **A shared Wi-Fi air over a socket (for POMEGRANATE's M1).** The MT7921 is modelled
     as a station, and the air it hears — nearby access points and, in monitor mode, client
     devices — is simulated in C inside one QEMU instance. That is right for a station but
     cannot carry a device that is itself an access point, frame injection, or two emulated
     Flipper Ones hearing each other. This adds a shared air over a socket, on the LoRa and
     cell pattern (an `air` chardev, `scripts/wifi_air.py` the medium), **alongside** the
     station model and off unless asked (`run --wifi-air`), so nothing that passes today
     changes. It is the first step of POMEGRANATE (github.com/KaraZajac/POMEGRANATE), a
     Flipper One–native Wi-Fi security platform built against this emulator.
     - **The chardev.** `mt7921.c` gains an `air` `CharFrontend` (property `air`, the global
       `mt7921.air`), opt-in. Newline-delimited JSON, as the LoRa air has it: a frame the chip
       transmits is written `{"tx": {ch, band, dbm, payload}}`; a frame the medium relays
       arrives `{"rx": {...}}` and, when the chip is sniffing that channel and the host is
       taking frames, is heard through the existing `air_rx` (its RXD, RCPI, the monitor's
       queue). The transmit tee sits in `wifi_tx`'s 802.11 branch.
     - **The medium.** `scripts/wifi_air.py` connects to each device's `wifi-air.sock`
       (`-n NAME`, repeatable, like `lora_air.py`) and relays every frame to the other devices
       on its channel, so with two or more Flippers one radio hears another's. It also beacons
       a test network of its own (POMEGRANATE-TEST on channel 6 by default) so a single device
       has something to hear, and logs each frame by what it is (beacon, probe, deauth, data).
     - **Checked.** `scripts/wifi_air_check.py` (new) boots a device with the air, runs the
       medium, puts the chip in monitor mode on channel 6, and verifies both directions: the
       medium's beacon is heard (`bss`, its SSID, channel 6), and a probe the chip transmits
       out of the monitor interface reaches the medium. PASS, 105 s. `linux_check` unchanged
       (the air is off without `--wifi-air`): PASS. `scripts/setup_qemu.sh` rebuilds the one
       object; no QEMU patch (the model is the Flipper One machine's own).

151. **Reactive client devices in the shared air (POMEGRANATE M1, increment 2).** The air
     from 150 was a bare relay with a lone beacon; a monitor on the channel heard one network
     and no one on it. This gives the medium its own participants, the shared-air equivalent
     of the in-C `air_stas[]`: a test access point that answers, and a few client devices that
     behave. Only `scripts/wifi_air.py` and its check change — no C, so no QEMU rebuild, and
     `linux_check` (which exercises the in-C air, not this medium) is untouched.
     - **The test network answers.** `wifi_air.py`'s beacon becomes an `AP` participant: it
       beacons POMEGRANATE-TEST, answers probe requests (wildcard or its own SSID) with a
       probe response, and takes a client through open-system authentication and association,
       handing out an AID and tracking who is joined. A deauthentication on the air drops that
       client from its table.
     - **The clients react.** Each `Client` is a small state machine (scan → auth → assoc →
       up). It probes with a **fresh random, locally-administered MAC and no network name**
       (as phones and laptops do now; classic Karma is dead), joins any open network it hears
       under a **stable** identity MAC, carries a little QoS data to and from the AP, does a
       background scan now and then, and — when a deauthentication is put on the air at it —
       drops and, after a short backoff, handshakes back in. Each carries a WPS element naming
       what it is (a Phone, a Laptop, a Tablet; the same category/subcategory taxonomy the
       in-C air uses), so a monitor reads one device kind from another. The medium delivers
       every frame to the real device(s) **and** to its own participants, so a handshake
       resolves in one pass and a real chip on the channel sees the whole populated network.
     - **Unicast on the chip.** A client's probes and the beacon are broadcast and heard
       anyway; its authentication, association and data are unicast to another station, which
       the scan's `DROP_OTHER_UC` filters out (see the in-C air entry). The check clears that
       bit through mt76's debugfs exactly as FlipCTL's wifi-monitor claim does, and then the
       chip hears the clients at work.
     - **Checked.** `scripts/wifi_air_check.py` grows two checks on the one booted device:
       the clients populate the air (several transmitters, data to the AP, probes, WPS names
       — end to end on the chip, unicast let in), and a deauthentication injected at one
       client makes it re-authenticate and re-associate on the air (the medium records it;
       the others keep their link). Full run PASS, 113 s.

152. **The device as an access point (POMEGRANATE M1, increment 3).** The MT7921 was modelled
     only as a station. Now it can be an access point: a host AP on the chip (hostapd, or here
     wpa_supplicant's AP mode — hostapd is not in the image, the mt76 path is the same) beacons
     a network of the host's onto the shared air and takes clients. Found the way the rest was:
     ran an AP on the chip and read what the driver sends, by logging the two UNI commands the
     model had only acknowledged (`BSS_INFO_UPDATE`, `STA_REC_UPDATE`). mt76 offloads the
     beacon to the firmware; the association is the host's.
     - **The beacon offload.** `BSS_INFO_UPDATE` (UNI 0x02) carries TLVs; its `BCN_CONTENT`
       (tag 7) hands over the beacon frame behind a 32-byte TX descriptor, with an enable, and
       `RLM` (tag 2) the channel. The model keeps the beacon (`oap_*`), takes its BSSID from
       the frame (address 3) and its channel from the DS parameter, and from then on puts it on
       the shared air on that channel every 100 TU, its TSF and sequence number moving — the
       firmware's offloaded beaconing. Enable off, or the last device gone (`DEV_INFO_UPDATE`),
       stops it.
     - **Receiving as an AP.** A frame on the air on the AP's channel is now heard whether or
       not the chip is sniffing (`wifi_air_heard`), and a frame to the AP's BSSID counts as
       "to us", so the RX filter lets it in (`air_rx`; the AP's BSSID is the chip's MAC). A
       client's authentication, association and data go up to the host; the host answers, and
       its frames go out on the AP's channel (`wifi_tx` now transmits on the AP channel when
       it is an AP). `STA_REC_UPDATE` is still only acknowledged — the station table is the
       host's; the chip only carries the frames. Beside the synthetic AP (`ap_*`, the networks
       a station joins), not instead: that is guarded by its own BSSID match and runs only
       while sniffing, so the two never cross.
     - **Checked.** `scripts/wifi_ap_check.py` (new): a device with the air runs an open AP
       (POMEGRANATE-AP, channel 6); the medium (`wifi_air.py --no-beacon --clients 1`) hears
       the beacon on the air, and its client joins — associated at the host (`iw station dump`,
       `wpa_cli` all_sta `[ASSOC]`), its association request and the host's response both on
       the medium. PASS, 89 s. No regression: `wifi_air_check` (the monitor side) PASS, 114 s;
       `linux_check` (station, monitor, the synthetic air) PASS, 402 s. `wifi_air.py`'s clients
       are now independent of its own test network, so one can join a device's AP.
       `setup_qemu.sh` rebuilds the one object; no QEMU patch.

153. **Two Flipper Ones, red against blue (POMEGRANATE M1, increment 5 — M1 done).** The
     headline: two emulated Flipper Ones on one shared air, one attacking, one detecting, with
     nothing between them but `scripts/wifi_air.py`. It needed no new model code — it is what
     the shared air (log 150), transmit onto it (teed in `wifi_tx`), and receiving as something
     other than a station (logs 151–152) already add up to. A check only.
     - **The setup.** Both devices boot with `--wifi-air` and nothing else, so neither has a
       synthetic air of its own (that wants the `--wifi` netdev); the only thing on the air is
       what one of them transmits. One medium (`wifi_air.py -n red -n blue --no-beacon
       --no-clients`, a bare relay) joins them.
     - **Red.** From a monitor interface it injects, for 16 s, a rogue access point's beacons
       (POMEGRANATE-EVIL, a spoofed BSSID, channel 6) and a flood of broadcast
       deauthentications spoofing a target BSSID — a beacon flood and a deauth flood, as mdk4
       or aireplay would. Both go out through `wifi_tx` onto the shared air.
     - **Blue.** In monitor mode on channel 6 (`wifi_sniff.py`), it hears both through the
       medium: the rogue network's beacon (a BSSID and SSID it has no business seeing), and the
       deauthentication flood (dozens of deauth frames from the spoofed BSSID). Broadcast
       frames, so its scan filter lets them in without the debugfs clear.
     - **Checked.** `scripts/wifi_redblue_check.py` (new): red's rogue AP beacon is flagged by
       blue (`bss` has POMEGRANATE-EVIL on channel 6), and red's deauth flood is flagged
       (≥ 20 deauth frames spoofing the target). PASS, 140 s (two devices booting). No model
       change, no QEMU rebuild. **M1 is done**: the emulator carries POMEGRANATE — a populated,
       reactive shared air, the device as an access point, injection, and two Flippers meeting
       on it, red against blue.

154. **As a real one reads: the A72s' revision, the OTP's first bytes, the PMIC's rails and
     the power monitors on them.** The sbc-bench run of a rev. F0B0C1 (log 149; RESEARCH.md,
     "A real Flipper One, measured") is a real Flipper One's own readings. Where the
     emulator's differed, they are now that unit's.
     - **The A72s are r1p0** (MIDR 0x411fd080), as the RK3576's, where QEMU's cortex-a72 is
       r0p3; the A53s are r0p4, as QEMU's already were (the CPUs' `midr` property). `lscpu`
       says "Stepping: r1p0" as the run does. No erratum of Linux's tells an A72 r0p3 from
       an r1p0.
     - **The OTP's first bytes** are a real RK3576's: Rockchip's "RK", the cpu-code 35 76,
       then 22 00 ff 00 01 01 (a cpu-version of 0). The ID after them stays the emulator's
       own ("FlipperOneEmu"), not a real chip's. sbc-bench finds the chip by that "RK" line:
       "Rockchip RK3576 / 35 76 22 00 ff 00  01 01 46 6c 69 70 70 65", where the real one
       gives "... 01 01 4e 59 31 37 48 00". Before, the first two bytes were 0, and sbc-bench
       found no line.
     - **The RK806 at power-on** is as its own sequence leaves it on the Flipper One: on, every
       regulator its device tree has on at boot (all but PLDO4, `vcca_3v3_s0`), at the
       voltage the tree fixes, or that the real one's Linux reads where the tree sets none
       (`vdd2_ddr_s3` and `vddq_ddr_s0` 750 mV, `vdd_ddr_s0` 850 mV, `vdd_npu_s0` 750 mV);
       the CPU, GPU and logic rails at 750 mV until cpufreq and devfreq set them. Before,
       every regulator started off and at its lowest voltage: Linux turned them on, brought
       the NPU's and the GPU's up from 500 to 550 mV (`vdd_npu_s0: Bringing 500000uV into
       550000-550000uV`, which a real one never logs), and left the logic and DDR rails at
       550 mV, where the device has 750 and 850. The PMIC is powered by the RK3576's rail,
       so it starts again with it (it is reset with I2C1). `rk806_output_uv()` gives what
       a regulator puts out (its enable bit and ON_VSEL, by the driver's ranges).
     - **The power monitors follow their regulators.** An INA4230 channel's rail is up while
       the RK3576 runs and its RK806 regulator is on. The CPU rails, the NPU's and the card's
       I/O rail read their regulator's voltage (cpufreq's for the clock; 3.3 V, or 1.8 V for
       a card at UHS); the others read the run's voltages: 748 mV for `vdd_0v75_s3`, 857 for
       DDR, 507 for VDDQ, 758 for the logic, 833 for HDMI (its tree's 837.5 mV, on a rail
       named 0v75), 1.05 V for VDD2, 1.78 V for the 1.8 V rail, 3.29 V for the 3.3 V ones,
       3.33 V for the control board's. Their currents at rest are the run's, and eight read
       negative, as on that board in both of its readings (their shunts the other way round
       to the monitor's inputs): `vdd_0v75_s3`, DDR (-250 mA), the GPU, the logic (-140 mA),
       the little cores (-95 mA), `vdda_0v75`, `vdda_0v85` (-241 mA) and `vcca_3v3`. The MCU
       firmware's `power consumption` reads them as such, negative shunt voltages and all.
     - **The NPU's rail reads 0 V**, as on the device: Linux turns its regulator off once
       booted, nothing using it. Two rails differ from the device's, from what the emulator
       does not model: the GPU's reads 0 V, where a real one keeps it at 753 mV (Panfrost
       lets the GPU's regulator go when the GPU does not answer its reset); and the card's
       I/O rail stays at 3.3 V, where the device's is at 1.8 V (the emulated card does not
       run at UHS, so its `vqmmc` stays at 3.3 V).
     - **The CPU rails under load.** The run's two snapshots differ by only a few mA (118 and
       127 mA on the big cluster's rail, -95 and -86 mA on the little one's), though the
       second was taken with all eight cores busy. But its energy counters gained 1.17 W on
       average on the big rail and 0.38 W on the little one over the benchmarks, against
       some 0.1 W at rest. So the model keeps its draw for each running core (350 mA an A72,
       120 mA an A53, at the cluster's top clock), on the run's values at rest: idle, the big
       rail reads 924 mV and 117 mA (the run: 921 mV, 118 mA).
     - **Checked.** `smoke_test` PASS (43 s): with the RK3576 off, the control board's
       3.33 V at 41 mA, as a real one's, and the RK3576's rails at 0. `linux_check` PASS
       (420 s), four of its checks new: the cores' MIDRs, the OTP's first ten bytes, five of
       the PMIC's rails as they come up (the NPU's off), and the monitors on them (the NPU's
       rail at 0 V, the logic's at 758 mV with its current negative, DDR's at -250 mA, the big
       cores' rail at their regulator's voltage, read between two readings of it).
       `--uboot` PASS (347 s). `setup_qemu.sh --build` rebuilds the objects; no QEMU patch.

155. **The newest firmware: the MCU's of 4 December, Flipper OS's build 2512.** Flipper's
     builds since the emulator's last: the MCU firmware dev-04122026-61fa6126, 26 commits
     past dev-27112026-ecad3c03 (a new home screen and menus, the screen stream run-length
     encoded, auto power off, the battery on the home screen, the main expander left to a
     running host); and Flipper OS 2512, past 2505 (kernel 7.4.0-rc5-g4d6b7247c3d2, and
     U-Boot 2027.01-rc3 on its card). The emulator runs both; three things needed work,
     none of them in the models.
     - **The screen stream's frames run-length encoded** (the firmware's #311,
       `frame.proto`'s RUN_LENGTH): opcodes, one with its high bit set followed by (op &
       0x7f) pixels as they are, any other by one pixel repeated op times; PLAIN when that
       would be no smaller. `scripts/fo_rpc.py` decodes them (it took PLAIN alone and
       stopped at anything else). Checked against a port of the firmware's
       `rle_compress()` with its constants (runs of up to 127, a threshold of 3): 303
       frames, random and screen-like, back as they were. A frame is a few per cent of its
       37 KB (the moving desktop's some 1 KB): over the CLI's UART at 115200 baud the
       desktop streams at about 11 frames a second, 0.09 s a frame, where a PLAIN one
       took 3.5 s.
     - **The home screen anew** (#310 and on): a dolphin's scene that moves (ten frames a
       second), three tabs over the soft keys (View: Help, Power, Edit: Settings), a Power
       Menu over it (Start, Power OFF; over a running Flipper OS: Stop, Reboot), the scene
       moving behind it, dimmed, twice a second. The smoke test's keys through the RPC
       (Down, Up, Back) were judged on the whole screen held still, in the old desktop's
       Power tab, which is gone; now on the Power Menu's box, which holds still while the
       scene behind it moves.
     - **U-Boot on build 2512's card never boots** (OS-12, docs/FIRMWARE_BUGS.md): it is
       built without its boot menu (CONFIG_EXPO), so its boot command's `bootflow menu`
       fails ("Menu not supported") and `else run bootcmd` starts the scan again, for
       ever (every two seconds or so; Ctrl-C does not stop it), until its heap runs out
       ("ERROR : xrealloc failed"). The emulator is not in it: the card's entries are found
       each time round, and from U-Boot's shell `bootflow select` and `bootflow boot` boot
       one. `linux_check --uboot` types the boot command without its `else`; when the menu
       is not supported it boots the entry from U-Boot's shell, and after a reboot it stops
       U-Boot at its start (`s`, sent without waiting) to do the same.
     - **What the firmware does now, as the device would:** an hour without a key, with the
       Linux side off, and the MCU powers the board off ("Power OFF in 1h" on its home
       screen; the host holds the countdown while it is powered), so an emulated Flipper
       One left at its desktop goes off as a real one does (a charger or a computer on the
       USB-C port, `usb 1` or `usb 2`, starts it again). The battery on the home screen is
       read once, at the MCU's start, and only with the Linux side off: the emulator starts
       as a device found in use (log 85), so its home screen shows the battery as unknown,
       as a real one's does after its MCU restarts under a running host; after a cold start
       (`power reboot`) it shows 80. The main expander stays with a running host across an
       MCU restart ("Host is powered: the CPU keeps the main expander"), which the model
       already allowed.
     - **Flipper OS 2512's tree:** the card's supply is a regulator of its own, switched by
       GPIO0_B6; the emulated card does not depend on it. Nothing else of the tree changed
       but its numbering.
     - **FW-02, fixed upstream:** the stream's thread now takes the newest frame itself
       after each send (#311), as FW-02's entry proposed. Checked
       in the emulator: eight quick runs of keys through the RPC in the Settings menu
       (two to five presses, 30 to 300 ms apart), each ending with the last frame as the
       screen is, and the menu's opening too. FW-02 is marked fixed upstream; FW-03 to
       FW-06 are in code this update did not touch.
     - **Checked.** `smoke_test` PASS (42 s) on the new MCU firmware; `linux_check` PASS
       (419 s) on build 2512 with it; `--uboot` PASS (346 s), its boot menu noted as
       OS-12's, entry 7 booted from U-Boot's shell, and again after the reboot. No model
       change, no QEMU rebuild.

156. **The microSD card at UHS-I: SDR104 at 1.8 V, as a real one's runs.** The real unit's
     card I/O rail reads 1.80 V (`vccio_3v3_sd_s0`, sbc-bench; log 154): its card runs at
     UHS-I, and Flipper's device tree asks for it (`sd-uhs-sdr104`, max 200 MHz). The
     emulated card stayed at high speed and 3.3 V: QEMU's card had no CMD11 and never said
     it could switch, so Linux never tried.
     - **The card (QEMU patch 0031, `hw/sd/sd.c`)**, with a property of its own, `uhs`
       (off by default: no other card changes): ACMD41 with S18R set answers S18A, then
       CMD11 (VOLTAGE_SWITCH) in the ready state switches its signalling to 1.8 V, and it
       holds CMD and DAT[3:0] low until the host signals at 1.8 V too (the switch done).
       At 1.8 V its CMD6 offers what a card at 3.3 V leaves out (SDR50, SDR104, DDR50),
       which is also how a host tells a card still at 1.8 V from before; it stays there
       until it is powered off. Its state goes into a vmstate subsection while at 1.8 V.
     - **A bug of QEMU's, found on the way:** its tuning block (CMD19) had two bytes of
       its 4-bit pattern wrong (0x0f, 0xfc at 4 and 5, the fifth row's, where the
       Physical Layer Specification's table 4-2 and Linux have 0xff, 0xcc). Every tuning
       failed ("All phases bad!", "tuning execution failed: -5"), and so did the card's
       start at SDR104: Linux tries four times and gives up, so the root never came.
       Corrected in the patch.
     - **The host (`dw_mshc.c`):** a CMD11 sent with VOLT_SWITCH gives VOLT_SWITCH
       (RINTSTS bit 10, HTO's) with its CMD_DONE, as Linux's dw_mmc and U-Boot's wait for;
       STATUS's data_busy is the card's DAT0, low while it holds it; and when the card's
       clock starts again (an "update clock" command with CLKENA on) it sees the board's
       I/O rail: the RK806's PLDO5 (`vccio_3v3_sd_s0`), through `io_mv` from the board.
       Linux sets the rail and UHS_REG's VOLT_REG, U-Boot the rail alone, so the rail is
       what the card answers. PWREN let go is the card's power off: it starts again at
       3.3 V. The RK3576's own tuning phases (TIMING_CON0/1) were kept already.
     - **In Linux:** "new UHS-I speed SDR104 SDHC card", tuned ("All phases work, using
       default phase 0"), at 198 MHz (the CRU's 200 MHz request), `ios` timing 6 (sd uhs
       SDR104) and signal voltage 1.80 V; the regulator at 1.8 V, and its power monitor
       (0x46's second channel) at 1800 mV, as the real unit's 1.80 V. So the power
       monitors' one difference from the real unit's readings left is the GPU's rail
       (the GPU is not modelled).
     - **U-Boot** (2027.01-rc3) stays at high speed and 3.3 V, as before (`mmc info`:
       "SD High Speed (50MHz)", the rail 3.3 V): it is built with UHS's modes, but its
       Rockchip DesignWare driver gives its host high speed alone (it does not read the
       tree's `sd-uhs-sdr104`). A reboot (the RK3576 restarted, its card with it) comes
       back at 3.3 V for U-Boot, and Linux switches again.
     - **Checked.** `linux_check` PASS (413 s), a check of the card new: `ios`'s SDR104 and
       1.80 V, the rail's monitor at 1800 mV; `--uboot` PASS (316 s), `--maskrom` PASS
       (15 s), `smoke_test` PASS (42 s). QEMU patch 0031 (existing checkouts re-run
       `scripts/setup_qemu.sh`); next patch 0032.

157. **Another catalogue than FlipCTL's: `app install NAME --catalogue URL|PATH`.** An app was
     installed from a file of this PC's or from FlipCTL's own catalogue (flipctl-apps'
     `apps.toml`) only. POMEGRANATE ships its panel app through a channel of its own (an
     `apps.toml` beside the app), which its docs flagged as needing this.
     - **`fo_app.py catalogue NAME [URL]`** takes the catalogue at URL ("@gw" as `fetch`
       has it: passt's gateway, this PC's loopback). An entry's `url` relative to the
       catalogue's own is taken from beside it. The runtime a script needs (`runtime =
       "py"`) comes from that catalogue, or else from FlipCTL's: a channel of its own apps
       alone, as POMEGRANATE's is, still gets the Python Runtime.
     - **`--catalogue`** on the launcher's `app install NAME`: a URL as it is, or an
       `apps.toml` on this PC (or its folder), whose folder the launcher serves on this
       PC's loopback for as long as the install takes, as it does a single file.
     - **Checked** on a device of build 2512 (`run --linux --net`): a folder with an
       `apps.toml` and an app beside it (its `url` relative): the app installed into
       `~/Apps/Test`, the Python Runtime fetched from FlipCTL's catalogue along with it, 31
       MB; installed again with the runtime there already; a wrong SHA-256 in the catalogue
       refused, the file left out and the launcher's exit status 1.

158. **WPA2 on the shared air for real, and the device as a WPA2 access point.** The shared
     air's medium (`scripts/wifi_air.py`) advertised WPA2 for the air picture only, and its
     clients joined open networks alone. POMEGRANATE's handshake capture, its downgrade test
     and an enterprise evil twin all need secured networks with real clients on them.
     - **The ciphers** (`scripts/air_crypto.py`, standard library only, pure Python): AES
       (the S-box generated, not typed), its key wrap (RFC 3394) and CCM (RFC 3610, CCMP's),
       MD4 and DES for MS-CHAPv2 (RFC 2759) and its keys (RFC 3079), 802.11's PRF, PTK and
       EAPOL-Key MIC. `python3 scripts/air_crypto.py` checks each against its published
       vectors: FIPS-197, RFC 3394 4.1, RFC 3610 #1, RFC 1320, the classic DES example, RFC
       2759 9.2 (ChallengeHash, NtPasswordHash, NT-Response, AuthenticatorResponse), RFC
       3079 3.5.3, 802.11i's PRF test case 1, the PSK of 802.11 J.4: 19 of 19.
     - **WPA2-Personal in the medium** (`--beacon-security wpa2`, `--beacon-psk`): its AP
       runs the 4-way handshake after an association (message 1, then 3 with its GTK wrapped
       under the KEK, each retried four times; a wrong MIC, a wrong passphrase: let go), and
       its clients, told passphrases (the medium's own; `--client-psk SSID=PASS` for a
       device's AP), answer it; then their data is CCMP's both ways. A client's payload is
       an LLC/SNAP frame now (IEEE 802's local experimental ethertype, 0x88b5, its name in
       it), which an AP's host receives as such.
     - **The device as a WPA2 AP: its data went nowhere.** On a device running an AP on the
       air (log 152), mt76 hands the chip its data frames as 802.3 (its encapsulation
       offload), and the model sent 802.3 frames to the station side's uplink (passt) only:
       nothing an AP sends its clients reached the air, Linux's EAPOL message 1 among them
       (the open AP's check had looked at the association alone). Now an 802.3 frame from
       the host while the chip is an AP goes onto the air as the chip makes it: QoS data
       from the DS (addr1 its destination, addr2 the BSSID, addr3 its source), LLC/SNAP and
       its ethertype, EAPOL at TID 7. The keys the host installs (STA_REC_UPDATE's KEY_V2,
       tag 0x11: CCMP's, by WLAN index; its "add" is Linux's set_key_cmd, SET_KEY 0) are
       kept, and a frame to an index with a key goes onto the air CCMP-ciphered (its key
       index in the header: a group frame's the GTK's), as the chip ciphers it.
     - **Two things a real client does, found against Linux's authenticator:** it leaves its
       WPS element out of a secured network's association (wpa_supplicant's AP code took it
       as a WPS enrolment and waited for EAP-WSC, never starting the 4-way handshake), and
       it carries WMM's element (an AP sends a station without it plain data, a 24-byte
       header, which the clients had not read). The medium's frames are read by their
       header's length now, QoS or not.
     - **Checked.** `wifi_air.py --selftest` (in this process, no device): three clients
       keyed as their AP, its CCMP data taken; one with another passphrase kept out; a
       capture of messages 1 and 2 checked with the passphrase, as a cracker would, and not
       with another. `scripts/wifi_wpa2_check.py` (new; a device): a WPA2-PSK AP on the
       chip (wpa_supplicant's AP mode) beacons; the medium's client runs the 4-way handshake
       with Linux's authenticator and is authorized (so Linux took its messages 2 and 4, it
       Linux's 3, its GTK unwrapped); its CCMP data reaches the AP's interface deciphered by
       mac80211; and the AP's own frames to it, ciphered by the chip with the key Linux gave
       it, are deciphered by the client: PASS (109 s). Three CCMPs
       agree, the medium's (Python), the chip model's (C, QEMU's AES) and mac80211's.
       No regression: `wifi_air_check` PASS (112 s), `wifi_ap_check` PASS (93 s),
       `wifi_redblue_check` PASS (135 s), `linux_check` PASS (413 s). The model rebuilt;
       no QEMU patch.

159. **WPA2-Enterprise on the shared air: 802.1X, and an evil twin.** POMEGRANATE's
     enterprise evil twin asks whether a client checks the server's certificate, and
     captures what it gives if not; it needs clients that speak EAP the ways real ones do.
     - **The tunnel** (`scripts/air_eap.py`): TLS 1.2 through Python's ssl on memory BIOs,
       either end; its keying material (the MSK, PEAP's label "client EAP encryption",
       EAP-TTLS's "ttls keying material") from the master secret ssl writes to its key log
       (Python's ssl has no exporter) and the two hellos' randoms, through TLS 1.2's PRF.
       Both ends' MSK agree. The medium's test CA and its server's certificate are made once
       with the openssl command (`build/air-certs/`, kept out of the repository), and an
       evil twin's, of a CA of its own.
     - **EAP**, a supplicant's and a server's: EAP-MSCHAPv2; PEAP (PEAPv0: its inner EAP
       without a header but for the EAP-TLV result) with MS-CHAPv2 inside; EAP-TTLS with PAP
       (Diameter's AVPs); the TLS messages fragmented at 1000 bytes and each fragment
       acknowledged; a NAK naming the method a client wants. A client's profile: its method,
       identity and password, the outer identity it gives in the clear
       (anonymous@domain), and the CA it checks the server against, or none. The server
       keeps every MS-CHAPv2 response and PAP password it is given, as a twin's would.
     - **In the medium** (`--beacon-security wpa2-eap`): its AP's RSN element has the 802.1X
       AKM; after an association it runs EAP (its requests retried), then on EAP-Success the
       4-way handshake with the MSK's first 32 bytes as its PMK. Its clients by default:
       user<i>@air.test, PEAP, PEAP and EAP-TTLS in turn, the first of each three checking
       the medium's CA; `--client-eap SSID=METHOD:IDENTITY:PASSWORD[:novalidate]` for a
       device's network. The device's monitor reads it: `wifi_sniff.py` counts each
       transmitter's 802.1X (EAP's methods, its successes, the 4-way handshake's messages)
       and the identities sent in the clear.
     - **Checked.** `python3 scripts/air_eap.py`: tunnels (a client checking the server up;
       data through it; both MSKs the same; a client trusting another CA refuses the
       server, one checking nothing takes any), then each method with the right password
       (both MSKs the same) and a wrong one (refused), and a twin: the checking client gives
       it nothing, the PEAP client that does not its MS-CHAPv2 response (its password found
       from it offline), the EAP-TTLS one its password itself: 14 of 14. `wifi_air.py
       --selftest` has the same twin on the air: the medium's enterprise network first,
       each client keyed from its MSK, then the twin in its place. `scripts/wifi_eap_check.py`
       (new; a device's monitor, listening
       before the medium starts: a client authenticates within a second or two): each
       client's EAP identity heard in the clear, the outer one (anonymous@air.test);
       PEAP's and EAP-TTLS's exchanges, and the EAP-TTLS client's NAK of the PEAP offered
       first; each one's EAP-Success, then its 4-way handshake, then its data protected:
       PASS (111 s). Linux's own 802.1X authenticator is not in the
       image (hostapd), so the device as an enterprise AP is POMEGRANATE's to stand.

160. **The shared air's clients speak IP: DHCP, DNS, the web, and a captive portal's
     sign-in.** POMEGRANATE's captive portal (an evil twin's sign-in page) needs clients
     that do what phones and laptops do on joining a network: lease an address, look
     names up, run their operating system's captive-portal check, and sign in when a
     portal answers it. The medium's clients carried a marked LLC/SNAP frame and nothing
     else.
     - **`scripts/air_ip.py`** (standard library only, driven by Ethernet frames and the
       time, no sockets): `Host`, a client's IPv4: DHCP (DISCOVER, REQUEST; its host
       name; Windows asks for its answers broadcast, as it does; the portal API's URI
       of RFC 8910, option 114), ARP, DNS (its answers' compressed names), TCP (one
       connection at a time, in order, retried; its MSS 1460), HTTP/1.0. Then as its OS
       does: Android's check (connectivitycheck.gstatic.com/generate_204, 204 the
       internet), Windows' (www.msftconnecttest.com/connecttest.txt, "Microsoft Connect
       Test") or Apple's (captive.apple.com/hotspot-detect.html, "Success"); anything
       else is a portal: its redirect followed, its page's form filled in as a user
       would (the email and password fields theirs, the terms ticked, hidden fields
       kept) and submitted, then the check again; with an API named by DHCP, RFC 8908's
       JSON asked first and its user-portal-url followed. Then a DNS lookup every 6 to
       12 s of a name its OS looks up in the background (its clock, its push service,
       its store). `Net`, the network behind an access point: one host at .1 of a /24
       that is its clients' router, DHCP server (leases from .100), DNS server and web
       server, and `Portal`, what the web answers: the internet (each check answered as
       the real one is, names in TEST-NET-3), or a captive portal (DNS answering itself,
       every request redirected to its sign-in page until the client signs in; each
       sign-in kept). `python3 scripts/air_ip.py`: 7 of 7 (RFC 1071's checksum example,
       a UDP datagram's, a DNS name plain and compressed; each OS against the internet,
       then against a portal, each one's email and password, terms and token at the
       portal; a portal named by DHCP, its API asked).
     - **In the medium** (`scripts/wifi_air.py`): its clients Android, Windows and Apple
       in turn, each with its user's sign-in (user<i>@air.test, user<i>-wifi); on a
       network (associated, keyed if it is secured) a client runs a `Host`, its frames
       ToDS with their destination in addr3; it keeps the GTK from message 3's key data
       now (its KDE) and opens group frames under it. The medium's own network has a
       `Net` behind it (`--beacon-ip internet`, the default; `portal`; `portal-api`;
       `none`), its broadcasts under the GTK, key ID 1. `--selftest`, 10 of 10: on an
       open network each client finds the internet; on a WPA2 one behind a portal each
       signs in (Windows' DHCP answers under the GTK) and is through.
     - **A device's own portal: `scripts/wifi_portal.py`** (on the device, beside
       air_ip.py): a DHCP server, a DNS server answering every name with itself and a
       web server serving `Portal`'s pages, out of Linux's own sockets on the AP's
       interface (wpa_supplicant's AP mode brings up no DHCP or DNS). It writes a line
       for each lease, lookup, request and sign-in. A stand-in for POMEGRANATE's portal.
     - **Two things found on the way.** (1) The clients' WPS element in their
       association request: Linux's AP took it as a WPS enrolment on an open network
       too (log 158 found it for secured ones), forced 802.1X and kept the port shut —
       the station `authorized: no`, its data dropped (`rx drop misc`), deauthenticated
       when EAP-WSC timed out. Log 152's open AP had been checked for its association
       only. A phone puts none there; now no client does (their probes keep it, which
       names them), and `wifi_ap_check` asks for the station authorized as well. (2)
       The chip's broadcasts as an AP went out unciphered: mac80211 hands an AP's
       multicast and broadcast data over as 802.11 (no station for the 802.3 path),
       non-QoS, the chip to cipher it (TXD3's PROTECT_FRAME), and only the 802.3 path
       sealed (log 158). Now an 802.11-format data frame the host has the chip protect
       goes onto the air CCMP-ciphered under its WLAN index's key, a group frame's the
       GTK with its key ID; `ccmp_seal` takes a 24-byte header as well as QoS's.
     - **What a monitor reads on an open network** (`scripts/wifi_sniff.py`): each
       station's DHCP host name, the names it looks up, its web requests, and a form it
       submits in the clear (its fields' names: a portal's sign-in, its password among
       them; their values not printed).
     - **Checked.** `scripts/wifi_portal_check.py` (new; a device): the chip an AP with
       the portal on it, the medium's three clients joining it: each leases from Linux
       (its DHCP answers broadcast, through the chip), resolves its OS's check host
       through the portal's DNS, is redirected (its TCP against Linux's) and finds the
       portal, loads the sign-in page and submits its form (the portal has each one's
       email and password), checks again and is through: open PASS (108 s), WPA2 PASS
       (107 s; it failed with no leases before the chip sealed group frames). Within
       3.3 s of the medium's start all three are through. `wifi_air_check` listens
       through its deauthentication now: sim-0's rejoin in the clear (its DHCP host
       name, its lookup of connectivitycheck.gstatic.com and its GET of /generate_204),
       the others' background lookups: PASS (123 s).
     - **Two checks made sturdier on the way.** `wifi_eap_check` read its sniffer's
       report a fixed time after starting it; with more on the air the report (written
       all at the sniffer's end) was not there yet and every check came back empty. It
       waits for the report now. And the console helper (`linux_check.Console`) took out
       a kernel message only when it began a line: dw_mmc's "Interrupt latency" warning
       (logs 52 and on: its watchdog and the emulation's slow wakes) once came out in
       the middle of the sniffer's line, which split it and lost a device's name. A
       kernel message is taken out wherever it is now, its newline with it, so the line
       is whole again.
     - **No regression:** `wifi_air_check` PASS (123 s), `wifi_ap_check` PASS (92 s),
       `wifi_wpa2_check` PASS (109 s), `wifi_eap_check` PASS (116 s),
       `wifi_redblue_check` PASS (132 s), `linux_check` PASS (402 s). The model rebuilt;
       no QEMU patch.

161. **WPA3-Personal on the shared air: SAE, protected management frames, and a
     downgrade.** POMEGRANATE's downgrade test stands a WPA2-only twin next to a
     transition-mode network (WPA2 and WPA3) and asks which clients join it; its
     deauthentication attacks meet clients that protect their management frames. Both
     need clients that do SAE, and that keep a WPA2 fallback or do not.
     - **`scripts/air_sae.py`** (pure Python, standard library and air_crypto's AES):
       NIST P-256 (affine points, Python's modular inverse) and SAE (IEEE 802.11-2020
       12.4, RFC 7664's dragonfly): the password element by hunting and pecking
       (HMAC-SHA256 seeds of the two MACs and the password, KDF-Hash-Length to a value
       below the prime that is a curve's x, its y of the seed's parity; all 40 counters
       tried, as the standard has it), a commit (scalar, element), the keys (KCK, PMK,
       PMKID: the shared point's x through the KDF), a confirm (CN over the send-confirm
       counter and both commits). A peer's commit is refused off the group, its scalar
       out of range, its element off the curve, or our own reflected; an anti-clogging
       token is taken. AKM 8's pieces: the PTK by KDF-SHA256-384, the EAPOL-Key MIC by
       AES-CMAC (RFC 4493), BIP's MIC. `python3 scripts/air_sae.py`: 6 of 6 (RFC 4493's
       four examples, the curve's order, the same password element on both sides, two
       parties' PMK, PMKID and confirms, another password refused, a reflection
       refused), in 0.3 s.
     - **In the medium** (`wifi_air.py`): `--beacon-security wpa3` (SAE, management
       frames protected and that required, MFPR and MFPC) and `wpa3-transition` (PSK and
       SAE, protection offered), `--beacon-td` (Transition Disable in message 3). Its AP
       answers a commit with its own and a confirm, once checked, with its own, as
       Linux's does; refuses an association with SAE's AKM that did no SAE; puts the
       IGTK (key ID 4) in message 3 when management frames are protected. A client
       joins a network offering SAE with SAE (its commit, the AP's, its confirm, the
       AP's), associates with SAE's RSN element and keeps it (message 2 carries the
       same, as an authenticator checks), runs AKM 8's 4-way handshake (descriptor
       version 0) and keeps the IGTK. With PMF it takes a deauthentication or
       disassociation only protected — under its PTK (CCMP, a management frame's AAD and
       nonce), or to all under the IGTK (BIP's MMIE) — and notes a forged one. A network
       offering WPA2 only it joins with WPA2 unless it knows the network as WPA3
       (`--client-wpa3`; on the medium's own transition network the third client of
       each three) or was told Transition Disable: the downgrade a twin tries. The
       medium's log names SAE's frames and each beacon's kind.
     - **What a monitor reads** (`wifi_sniff.py`): each network's security (open, wep,
       wpa2, wpa2-eap, wpa3, wpa3-transition: a downgrade's target) and each
       transmitter's SAE frames.
     - **Checked.** `wifi_air.py --selftest`, 16 of 16: WPA3 joins (SAE, AKM 8, PMF, the
       AP's IGTK), another password refused at SAE's confirm; PMF: a forged
       deauthentication leaves a WPA3 client on while a WPA2 one drops, one its AP
       protects is taken; a transition network joined with SAE; a WPA2-only twin of it,
       not knowing the passphrase, gets the clients with a WPA2 fallback (their message
       2 checked offline with the passphrase, as a cracker would) and not the WPA3-only
       one; Transition Disable, after which no client joins the twin.
       `scripts/wifi_wpa3_check.py` (new; a device): the chip a WPA3 AP (wpa_supplicant's
       AP mode: hostapd's SAE and authenticator, PMF required); the medium's client runs
       SAE with Linux's (each one's commit and confirm on the air: the same password
       element from two implementations, each proving the password), then AKM 8's
       handshake, and is authorized with its management frames protected
       ([AUTHORIZED][MFP]); its data both ways (mac80211's CCMP, the chip's). Then the
       chip a monitor: it tells the medium's transition network as such and hears each
       client's SAE, and a deauthentication it injects at sim-0 leaves sim-0 on. PASS
       (145 s); against Linux's SAE at the first try. On the way the sniffer's new
       table of networks' security had taken the name of its listening time; this check
       caught it before any other ran it.
     - **No regression:** `wifi_air_check` PASS (124 s), `wifi_ap_check` PASS (92 s),
       `wifi_wpa2_check` PASS (108 s), `wifi_eap_check` PASS (115 s),
       `wifi_redblue_check` PASS (133 s), `wifi_portal_check` PASS (110 s),
       `linux_check` PASS (407 s). No change to the model.

162. **A shared Bluetooth LE air, and a scene of advertisers on it.** The MT7921's
     Bluetooth heard two LE devices of its own (log 104: the beacon, the sensor) and put
     nothing it advertised anywhere: the LE advertising commands were answered and
     dropped. POMEGRANATE's Bluetooth side scans for what is around (phones, earbuds,
     trackers, beacons), watches for a BLE spam, and advertises itself.
     - **The chip** (mt7921.c): with the "bt-air" chardev (`run --bt-air`,
       devices/NAME/bt-air.sock) its LE radio is on a shared medium, JSON lines as the
       Wi-Fi air's. It keeps what the host sets (LE Set Random Address, Advertising
       Parameters: the interval, the PDU's type, the own address's type; Advertising
       and Scan Response Data) and while advertising is enabled puts a PDU on the air
       each interval (at least 20 ms, with advDelay's 0 to 10 ms), from its public or
       random address as the host chose. What the air brings an LE scan reports as an
       LE Advertising Report, of its address's type: once per address, type and data
       when the host filters duplicates (forgotten when a scan starts), a scannable
       one's scan response too to an active scan. Without the chardev nothing changes.
     - **The medium, `scripts/bt_air.py`**: relays what each device advertises to the
       others (two Flippers: one advertises, the other's scan hears it) and hosts a
       scene, each at its own interval and signal, its data in each protocol's layout:
       an iPhone (Apple's Continuity: Nearby Info, from a resolvable private address
       that rotates, `--rotate`, 900 s as iOS's), AirPods with the case open (Proximity
       Pairing: the model, the batteries), an AirTag away from its owner (Find My's
       offline finding: the public key's first bytes its static address, the rest in
       its data), an iBeacon (a UUID, major, minor, its signal at 1 m), Eddystone's URL
       and UID beacons, Fast Pair headphones (their model ID), a Swift Pair mouse, a
       Samsung SmartTag, a Tile, a heart-rate strap (connectable, its service, its
       name). `--spam apple|android|windows|samsung|all` adds a BLE spam as a Flipper
       Zero's: every 20 to 50 ms a PDU from a new non-resolvable address, Apple's
       Nearby Action setup pop-ups and Proximity Pairing ones, Fast Pair model IDs,
       Swift Pair names, Samsung's buds and watches. `--selftest`, 6 of 6.
     - **What a scan hears, `scripts/bt_sniff.py`** (on the device, root): the HCI
       events off a raw socket (as btmon reads them) while BlueZ scans; each address's
       PDU, signal and count, and what it is from its data (iphone, airpods, airtag,
       apple-action, ibeacon, eddystone-uid/-url, fastpair, swiftpair, samsung,
       smarttag, tile, heartrate), its name, manufacturer and service data, an
       iBeacon's UUID, major and minor, an Eddystone URL, and how many addresses each
       kind came from (a spam's many). Its HCI filter is the kernel's hci_ufilter, 16
       octets with its padding: 14 were refused (EINVAL).
     - **BlueZ's own view, as on a real one:** its discovery lists only LE devices that
       advertise discoverable flags. The trackers, AirPods and AirTags advertise none, so
       `bluetoothctl scan on` never shows them; the raw HCI reports have them.
     - **Checked.** `scripts/bt_air_check.py` (new; two devices, red and blue): blue's
       scan hears the scene through the air, each advertiser told for what it is, with
       its data (the iBeacon's UUID, major and minor; https://example.com; the strap's
       name) and signal (the AirPods' -50 dBm, the AirTag's -74, within 4 dB); BlueZ's
       discovery lists the strap by name and not the trackers; red advertises (btmgmt's
       instance) and its PDU is on the air with the data its host set, blue's scan
       hearing it; a BLE spam's many addresses, each kind, heard by blue: PASS (170 s).
     - **No regression:** `wifi_air_check` PASS (126 s); `linux_check` PASS (406 s) on
       its second run. Its first had BirriaSDR's reads at 10 and 80 MSps 6.0 and 5.0 dB
       high (-34.0 and -41.0 dBFS for -40 and -46), the 40 MSps one right: a gain step
       of its program's own calibration, by the look of it, which the BT air does not
       touch (the model without the chardev only keeps what the host sets). Not seen
       before in the log, not again on the re-run: open, to look at with item 3.

163. **The newer board, rev. F0B1C2: the one the MCU firmware is built for by
     default.** The firmware has two targets, f1 and f2 (`targets/`, f2 its default
     build), and Flipper OS two trees, rev. F0B0C1 and rev. F0B1C2. The machine knew
     the second only by its SARADC code (log 86) and U-Boot's configuration; its MCU
     wiring was f1's, so the f2 build's log went unread (its log UART had moved) and its
     backlight stayed dark. What differs, from the firmware's pin files and its f2
     board code, the two device trees (`rk3576-flipper-one-rev-f0b0c1/-f0b1c2.dts`)
     and Flipper's own emulator of the MCU's board (flipperdevices'
     flipper-one-mcu-emulator, an m33mu fork of 28 November, AGPL; its board file is
     written from the Control A.4 and Main A.4 schematics; facts read, no code taken):
     - **The MCU's lines:** CPU_INT on GPIO42 (was 35), the jack's switch on 45 (42),
       the firmware's log UART on 44 (41). The screen's VCI supply is gone (the
       TPS62868 at 0x47 on the control bus, its enable on GPIO24; the f2 build drops
       its driver).
     - **The backlight:** an STI9287CA, its EN/PWM on GPIO13 (100 kΩ down), on while
       high, a PWM's share its brightness. GPIO6, which was the PWM, feeds its FB
       (analog dimming); the firmware leaves it an input.
     - **The Power LED, an RGB LED of its own** (common anode on 3.3 V): red through an
       NMOS whose gate GPIO10 pulls up (27 kΩ), so lit while the pin is high or let go;
       green on GPIO24 and blue on GPIO35, lit low; each a PWM's share. On F0B0C1 it is
       the second WS2812 chain's first LED; on F0B1C2 that chain has six, and the
       panel's LED 4 is the RGB LED, so the window draws both boards alike. The
       WS2812s get a boost the MCU enables on GPIO11 (100 kΩ down), besides each
       chain's switch on the control expander.
     - **The trackpad** is turned half round: the f2 build sets the IQS7211E's Flip X
       and Flip Y (TP_RX_SETTINGS 0x2B), so the board hands the chip the finger turned
       half round and the chip's flips (modelled since log 25) turn it back.
     - **The main board:** a BQ25798 charger (was a BQ25792; part number 011, and at
       power-on VAC_OVP 7 V, VBUS_BACKUP 80 % and EN_IBUS_OCP as TI's datasheet
       SLUSDV2C has them; the firmware logs "Detected BQ25798, revision 1"), the
       INA219's shunt 10 mΩ (4 mΩ; the firmware's `furi_power_config.h` and the tree's
       `shunt-resistor` agree), the main expander's P0_7 an output (nMUX_EN, high as
       the firmware starts it: the upper USB-C port's VBUS off). The USB-C port's
       FUSB302 INT_N goes to the RK3576's GPIO0_B5 (the tree's `usbc0` interrupt) and
       the MCU's GPIO34 (47 kΩ up) besides the expander's P0_3. The MT7921's 3.3 V is
       switched by the RK3576's GPIO2_B5 (`vcc3v3_wifi`, always on once Linux is up;
       off until then here, its pull assumed down): the chip is on with it and PMU_EN.
     - **Both boards:** the main expander's INT_N reaches the RK3576's GPIO2_A7 too
       (the trees' `gpio_expander` interrupt), as it does the MCU's GPIO39: Linux's
       expander driver had never had an interrupt. F0B0C1's tree calls its main
       expander a TI TCA6416; the firmware's driver uses a PCAL6416's registers on
       both boards (its latch and interrupt mask), so it stays a PCAL6416 here.
     - **Not modelled:** F0B1C2's SIM card detect (GPIO2_B2) and select (GPIO1_C0),
       whose sense the tree does not give; its UART1 (m1), whose other end is not
       known.
     - **The launcher:** the machine gets the board's revision on every start
       (`rev=`, from the firmware the device runs: an f2 build's name says f2), where
       only a U-Boot or installer start had it, so a direct kernel boot of an f2 device
       had F0B1C2's tree on an F0B0C1 machine. `run --board f1|f2` makes the flash anew
       from the newest build for that board; `status` shows the board.
       `smoke_test.py` and `linux_check.py` take `--board`; the smoke test checks the
       charger's part number against the board, the Linux check the SARADC's revision
       code and U-Boot's model.
     - **Found with it:** the HD3SS3220, which the model has on the USB-C port's plug,
       is USB-C2's in both trees (the upper port: a host's, its SuperSpeed lanes
       through the mux to the hub's port 3, VDD5 from `vcc5v0_device_s0`); and the
       upper ports' power is switched on the main expander (USB-A's VBUS on P1_2, the
       hub's 1.1 V on P1_1, F0B1C2's USB-C2 on P0_7 with the mux seeing a sink), which
       the model does not follow yet: next.
     - **Checked**, on each board: the smoke test PASS (68 checks, 42 s each; the
       charger's part number now among them, and each chip's line awaited in its own
       time: the USB mux's comes after "Startup complete", which the check had raced
       and lost once here); `linux_check` PASS (83 checks; F0B1C2 424 s, F0B0C1 416 s)
       and `--uboot` PASS (26; U-Boot's "Model: Flipper One rev. F0B1C2", 326 s, and
       328 s); `wifi_air_check` PASS (126 s). By hand on F0B1C2: its log read from
       GPIO44 ("Detected BQ25798, revision 1"); the backlight at 26 of 255 from
       GPIO13's PWM (the firmware's default level; dark after its 10 s timeout, back
       with a key); `led 4 0` to `3` light the Power LED red, green, blue and yellow
       through its PWMs; the chains' LEDs where the firmware puts them (BatteryWatt1
       on the panel's LED 7, UsbCharging on 11).

164. **BirriaSDR's levels read at fixed gain: the Linux check's flake of log 162.** Log
     162's first Linux check had BirriaSDR's reads at 10 and 80 MSps 6.0 and 5.0 dB
     high, the 40 MSps one right. Those are one LNA step each in the model's table:
     code 1 to 2 is 6.0 dB at 2.4 GHz and 5.0 dB at 5 GHz, and the check's levels (-40
     and -46 dBFS for carriers of -62 and -68 dBm) are the model's at code 1.
     libbirriasdr runs an AGC of its own while it reads, on by default
     (`birriasdr_set_agc_mode`, the release's header): this far below its target (an
     RMS of -30 to -12 dBFS) it steps 6 dB every 20 ms. The check took each level from
     a read's first 4,096 samples, so whether they came before the AGC's first step
     was the host's timing. The emulator was right and the check was not.
     `sdr_read.py` now sets manual mode and those codes (LNA 1, filter 0, digital 0)
     before its reads, as an app that wants calibrated levels would, and the levels no
     longer depend on when the samples come.
     - **Checked:** `linux_check` PASS with it on both boards (log 163's runs, 416 and
       424 s), the three reads at their levels.

165. **The upper USB ports as the board powers them, and USB-C2's mux where the trees
     put it.** The model had the HD3SS3220 at 0x47 as the USB-C port's controller,
     reacting to its charger. Both device trees put it on USB-C2, the upper port
     (`typec_up_con`: a host's and a source's, its SuperSpeed lanes through the mux to
     the hub's port 3), and switch the upper ports' VBUS on the main expander. USB-A's
     is on P1_2 (`vusb_typea_up`), USB-C2's on F0B1C2 on P0_7 (`vusb_typec_up`, active
     low), both from VCC5V0_DEVICE_S0 (P1_3). The f2 firmware's power service says the
     same: "USB-C2's switch turns on when nMUX_EN is low and the mux sees a sink". In
     the model, a device plugged in through QEMU's monitor connected whatever the board
     did.
     - **What Linux does, on F0B1C2** (its regulator summary): `vusb_typea_up` on,
       held by a consumer; `vcc5v0_device`, `vcc3v3_usb_mux` and `vdd1v1_hub` on;
       `vusb_typec_up` off until the mux reports a sink and Linux's `hd3ss3220` driver
       makes the port a host, which turns it on.
     - **The mux** (`usb_c.c`): its partner is what is plugged into USB-C2, a sink (its
       Rd), and it attaches to it as a DFP unless set to be a sink only. It sets
       INTERRUPT_STATUS at each change; its INT_N is low while that is set, its ID low
       while attached as a DFP. It works while VDD5 (VCC5V0_DEVICE_S0) is up; without
       it the chip does not answer on the bus and starts again as from reset. Its INT_N
       goes to the RK3576's GPIO1_C0 on F0B0C1 and to the main expander's P0_4 on
       F0B1C2.
     - **The hub** (`sl6341.c`): each port's connector has a VBUS the board switches,
       and a device there connects only while it is on; if it goes off under a
       connected device, the host forgets that device, as when one is pulled out. The
       hub tells the board what is plugged in or pulled out.
     - **The board:** USB-A's VBUS needs P1_2 and P1_3. USB-C2's needs P1_3 and the
       mux's ID, and on F0B1C2 P0_7 low too; on F0B0C1, whose P0_7 is an input, the ID
       alone (assumed). Each switch's power-good goes to the expander (P0_6, P0_5).
       The expander model now also reports which pins it drives low (`low`), for
       nMUX_EN. At the emulator's start (Flipper OS in use, the MCU restarting) the
       main expander's outputs are as Linux leaves them, which now includes USB-A's
       switch, the hub's 1.1 V and the header's rails.
     - **Not modelled:** the hub's own 1.1 V (P1_1) and reset (GPIO0_C4): the hub is on
       regardless. Also F0B0C1's mux holding the bus low without VDD5 (its tree keeps
       the rail on for that reason), and the switches' faults.
     - **Checked**, by hand on both boards (keyboards plugged in and pulled out through
       QEMU's monitor) and in `linux_check`, which has three new checks (PASS, 86 on
       each board: F0B1C2 420 s, F0B0C1 412 s):
       - a keyboard in USB-A enumerates on the hub's port 2;
       - one in USB-C2 enumerates on port 3 once the mux has seen it, with its
         interrupt counted. On F0B1C2 that interrupt arrives through the expander's
         P0_4, then the expander's own on GPIO2_A7 (wired in log 163); on F0B0C1 on
         GPIO1_C0. Its Type-C port becomes a host's (Linux numbers the two ports the
         other way round on each board), and on F0B1C2 `vusb_typec_up` comes on;
       - pulled out, it is gone, and on F0B1C2 its VBUS is off again.

       Also: the smoke test PASS on both (68); `--uboot` PASS on both (26;
       F0B1C2 323 s, F0B0C1 324 s).

166. **A scene of one's own for the SDR, recordings replayed in it.** What the MT7921
     heard as BirriaSDR's receiver was fixed (log 135): carriers at 2425, 2452.5 and
     5500 MHz, the Wi-Fi model's networks, the FPV transmitter on F4. An app's
     developer wants their own signals there: a drone's link, a beacon, a recording
     they made.
     - **The scene** (`run --sdr-scene FILE`, the chip's `sdr-scene`): a text file, a
       line per emitter, its centre in MHz and its level at the antenna in dBm, `#`
       to the line's end a comment. It takes the place of the built-in carriers and
       FPV transmitter; the access point's networks (`run --wifi`) stay:
       - `tone MHZ DBM`: a carrier;
       - `wifi MHZ DBM`: an 802.11 transmitter, 20 MHz wide, with a network's frames
         (a beacon every 102.4 ms, other traffic), as the access point's networks
         have them;
       - `fpv MHZ DBM`: an analog FPV transmitter, FM with PAL colour bars, as F4's;
       - `iq MHZ DBM FILE RATE [FORMAT]`: a recording at RATE samples a second, I and
         Q interleaved, little-endian: cs16 (the default, BirriaSDR's own), cs8 (a
         HackRF's), cu8 (an RTL-SDR's) or cf32 (GNU Radio's). Its path is relative to
         the scene's file. It is replayed over and over from each capture's start, its
         middle at MHZ and its power DBM on average. Up to 32 emitters.
     - **The replay** (`mt7921_sdr.c`): the file is mapped, its average power taken
       once and scaled to the level asked. Each capture's sample takes the
       recording's at that time, linearly between its samples, at the recording's
       rate whatever the capture's, moved by its centre's offset from the receiver's.
       The receiver's filter acts on it as on the other emitters. Not modelled:
       what a recording has beyond the capture's span folds in, since no filter takes
       it out first, and linear interpolation costs a tone a little (0.3 dB at a
       tenth of the recording's rate).
     - **Checked.** `scripts/sdr_scene_check.py` (new): it writes a scene of a carrier
       at 2430 MHz (-50 dBm) and two recordings it makes, each a tone. One is cs16 at
       10 MSps with its tone 1 MHz above its middle, put at 2445 MHz (-60 dBm); the
       other an RTL-SDR's cu8 at 2.4 MSps with its tone 300 kHz below, at 5790 MHz
       (-56 dBm). It boots a device from the Linux check's kept card with the scene,
       and BirriaSDR's reads on it (`sdr_read.py --read`, at fixed gain: dBFS = dBm
       + 22) find the carrier at -28.0 dBFS, the cs16 recording's tone at 2446 MHz
       at -38.3 and the cu8 one's at 5789.7 MHz at -34.4. Where the built-in 2425
       MHz carrier was is quiet (-105.1): PASS (79 s). No regression: `linux_check`
       PASS (86, 423 s), the built-in scene's reads as before.

167. **The 5G module's airplane mode: W_DISABLE1#.** Flipper's tree has the M.2 slot's
     W_DISABLE1# on the RK3576's GPIO2_B4, an rfkill of Linux's ("M.2 WWAN", not
     blocked by default), beside W_DISABLE2# (GNSS, log 134). The model left it
     unconnected: blocking the rfkill did nothing to the modem.
     - **What the module does.** The RM520N-GL's hardware design (pin 8, "Airplane
       mode control", active low) says "AT+CFUN=4 command or driving W_DISABLE1# pin
       LOW will set the module to airplane mode". Quectel's QCFG manual (its LTE
       modules') describes `AT+QCFG="airplanecontrol"[,<enable>]`, which answers
       `+QCFG: "airplanecontrol",<enable>,<status>`. With it at 1 the pin's edges
       enter and leave airplane mode, a `+QIND: airplanestatus,<status>` URC before
       each, and AT+CFUN=1 cannot leave while the pin is active; at 2, nor can QMI.
       That manual starts its modules at 0; the RM520N's design has the pin work
       without a word of the setting, so 1 here unless told. The setting is kept
       across the module's power cycles, as Quectel's configuration is.
     - **The model** (`rm520n.c`): the pin's level (the board's GPIO2_B4) does that,
       the mode being DMS's operating mode, AT+CFUN's. While the pin holds it, DMS's
       Get Operating Mode answers low power with Hardware Restricted set, and Set
       Operating Mode online is refused at 2 (libqmi's HardwareRestricted, 0x53).
       At each change of the mode, whatever made it: a call ends, NAS's clients
       that asked hear of the service gone or back, and DMS's clients that asked
       get an Event Report with the mode (DMS's Set Event Report, Operating Mode
       Reporting, now answered), after the answer to what changed it.
       ModemManager's current code waits for that indication and treats a refused
       Set Event Report as fatal; Flipper OS's 1.24.0 does neither. With the radio
       off, the air's packets no longer reach DIAG.
     - **On the device:** `rfkill block` on "M.2 WWAN" puts the module in airplane
       mode (`+QIND: airplanestatus,1` on the AT port, `+CFUN: 4`, AT+CFUN=1 answered
       `+CME ERROR: 3`). The modem is disabled with it (ModemManager's log:
       disabling, disabled, power low; its signal 0), and `qmicli
       --dms-get-operating-mode` says low-power, HW restricted yes. Unblocked, it is
       online and registered again in 2 s.
     - **Checked.** `linux_check --uboot`, which runs the modem, has a new check
       (the rfkill blocked: DMS's low power, hardware restricted, the modem off the
       network; unblocked: online, registered): PASS on both boards (27; F0B0C1
       327 s, F0B1C2 329 s), its DIAG checks (Rayhunter's) among them.

168. **F0B1C2, the board unless told.** The MCU firmware's default build is its f2
     target, for the board rev. F0B1C2 (log 163), but the emulator went on making
     F0B0C1s unless told. Now a new device is an F0B1C2 with the newest f2 build, and
     `run --board f1` makes an F0B0C1.
     - **What changes:** a new device's flash (`run` without `--uf2` or `--board`)
       comes from the newest f2 recovery .uf2 (the launcher's `BOARD`). A device keeps
       the board its firmware is for (its `firmware.json`), so the ones made before
       stay F0B0C1s. A build whose name says neither (`-f1-`, `-f2-`: one of one's
       own) is taken for f2, the firmware's default target. The machine's `rev` is
       f0b1c2 unless told (QEMU run by hand). The checks make F0B1C2s unless
       `--board f1` (`smoke_test`, `linux_check`, `sdr_scene_check`); the Wi-Fi and
       Bluetooth ones F0B1C2s now.
     - **Checked**, every check on the new default board: the smoke test PASS (68,
       41 s; `--board f1` the same); `linux_check` PASS (86, 459 s), its first run
       failing once on the internal microphone's recording (its check showed only the
       other channel's figures: now both channels'), not since; `--uboot` PASS (27,
       341 s); `--mcu-update` PASS (9, 169 s); `--lora` PASS (9, 218 s); `--maskrom`
       PASS (30, 16 s); `sdr_scene_check` PASS (80 s); `wifi_air_check` PASS (126 s),
       `wifi_ap_check` PASS (92 s), `wifi_wpa2_check` PASS (109 s), `wifi_eap_check`
       PASS (112 s), `wifi_wpa3_check` PASS (148 s), `wifi_portal_check` PASS (107 s),
       `wifi_redblue_check` PASS (134 s); `bt_air_check` PASS (169 s).

169. **SMS over QMI, as ModemManager has them.** The cell's air has played SMS for the
     modem since log 142 (a friend's, a silent one, commands for the SIM card), but
     only as DIAG logs them: the model took none (no QMI WMS), so ModemManager listed
     none and could send none.
     - **The module's memories** (`rm520n_sms.c`): the SIM's ("SM", 50 messages) and
       the module's ("ME", 255), as the RM520N's AT manual has AT+CPMS ("ME",0,255 as
       it comes; "SM",0,50 with a SIM). Each message is kept as 27.005's PDU mode and
       QMI's raw format give it (its SMSC's address, then its TPDU) with its status;
       with them the routes, the SMSC (the SIM's: +99900000100, the air's) and the
       last TP-MR. All of it is kept in the device's `modem-sms.json` (the launcher's
       `rm520n.sms-file`), as the SIM and the module's flash keep it: messages outlast
       the emulator.
     - **WMS** (service 5, in CTL's version list): what ModemManager 1.24 uses (its
       `mm-broadband-modem-qmi.c`, `mm-sms-qmi.c`): Get/Set Routes, Set Event Report
       and its Event Report indication, List Messages, Raw Read, Raw Write, Modify
       Tag, Delete, Raw Send, Send From Memory Storage, Send Ack; also Reset, Get
       Supported Messages, Get Message Protocol, Indication Register and Get Transport
       Network Registration Status. GSM/WCDMA's only: a CDMA mode's lists are empty.
     - **A message for the modem** (the air's `{"sms": {"smsc", "tpdu"}}`, now sent
       with each SMS a scenario plays) is first what a phone makes of it: a Type 0
       (TP-PID 0x40, TS 23.040 9.2.3.9) acknowledged and thrown away, as the standard
       says; (U)SIM data download (0x7F, class 2) the SIM's, not the host's; a message
       waiting indication's "discard message" thrown away. The rest go as their
       class's route says: stored (unread; over the one a "Replace Short Message Type"
       replaces) and told to each client that asked (an Event Report: the memory and
       index), given to them (a transfer route: the TPDU, to acknowledge), or thrown
       away. A new device stores every class in the module's memory but class 2, the
       SIM's own (TS 23.038), on the SIM; ModemManager reads the routes, keeps "ME"
       and sets classes 0 and 1 to it. (Not published: what the module's routes start
       at, and where a message with no class goes when only class 1's route is set:
       with class 1's here. Both assumed.) While the modem is off the network
       (airplane mode, the slot off), the air's SMS do not reach it.
     - **Sending:** Raw Send, or Send From Memory Storage: the PDU's SMSC, or the
       module's if it gives none; its TP-MR the module's next (TS 23.040 9.2.3.6), the
       message ID ModemManager reads; the SMS to the air
       (`{"sms": {"smsc", "tpdu", "rat"}}`), which the network takes while the modem
       is registered (otherwise a delivery failure, temporary).
     - **`cell_air.py`:** `--listen SECONDS` takes the modem's own SMS as the network
       does, each logged as sent (on LTE its Service Request, mo-Data; on 5G
       standalone RRC's mo-SMS and a Service Request for signalling; the SMS-SUBMIT in
       RP-DATA, the network's CP-ACK and RP-ACK, the modem's CP-ACK) and printed;
       `--echo` sends each back, its user data as it was, from its recipient. GSM's
       7-bit alphabet is now TS 23.038's table (with its extension), both ways; the
       scenarios' bytes are as before (all 28, their log packets compared).
     - **On the device:** `cell_air.py silent-sms sim-ota`, and ModemManager lists one
       SMS, the friend's ("See you at 8", received, storage me); the silent one and
       the SIM's two are in the QEMU log only. `mmcli -m 0 --messaging-create-sms` and
       `--send`: sent, message reference 1; `cell_air.py --listen --echo` prints it
       and sends it back; ModemManager lists the echo. `--messaging-delete-sms`
       deletes the friend's from the module's memory, and from `modem-sms.json`.
     - **Checked.** `linux_check --uboot`, which runs the modem, has three new checks
       (the friend's stored and listed, the silent one and the SIM's not; one sent,
       taken by the air and echoed back, received; the friend's deleted, the kept file
       the echo alone): PASS (30, 444 s), first time. By hand, the device it kept,
       started again: ModemManager lists the echo, from `modem-sms.json`.
       `linux_check` PASS (86, 459 s).

170. **SMS over AT, as the RM520N's AT manual has it.** Log 169's memories and routes
     are the module's, whichever side asks: now its AT ports take TS 27.005's commands
     too, as an app that talks to the modem itself uses them (`rm520n.c`'s
     `at_sms()`).
     - **The commands:** the message service (+CSMS, 0 or 1); PDU or text mode
       (+CMGF); text mode's character set (+CSCS: "GSM", "IRA", "UCS2"), its
       parameters (+CSMP: 17,167,0,0 as it starts) and how much its answers show
       (+CSDH); the SMSC (+CSCA); the memories (+CPMS: "SM", "ME", "MT" the same as
       "ME", their counts; mem3 is where WMS's routes store, so setting it sets them);
       listing (+CMGL, by status, "REC UNREAD" when none given), reading (+CMGR: an
       unread message read from then on), deleting (+CMGD, by index or its delete
       flags) and writing messages (+CMGW); sending one (+CMGS), or one stored (+CMSS,
       to its own recipient or another): after the "> " prompt, the PDU or the text,
       Ctrl-Z to send, ESC to cancel; cell broadcast taken (+CSCB) but none sent;
       +CMMS kept.
     - **New messages** (+CNMI: 2,1,0,0,0 as it starts, assumed: the manual gives
       none): stored, `+CMTI: "ME",<index>` on the first AT port (Quectel's URC port);
       with <mt> 2 (any class but 2's) or 3 (class 3's) given to the TE instead as
       `+CMT`, not stored (under +CSMS=1, +CNMA acknowledges it); status reports
       `+CDS` (<ds> 1) or `+CDSI` (2).
     - **Text mode's text** as the manual's 12.8 converts it (its tables 14 to 21):
       with GSM 7-bit, "GSM" the alphabet's own codes (LF out as CR LF); "IRA" ISO
       8859-1's characters as the alphabet has them, what it has not a space (its
       Greek letters, for one); "UCS2" a hex string of 16-bit characters. 8-bit and
       UCS2 messages, and any with a header, as hex whatever +CSCS says.
     - **Kept:** what +CPMS, +CSCA and +CNMI set, in `modem-sms.json` with the rest
       ("saved automatically", as the manual says of them); the others start again
       with the module. Errors are `+CMS ERROR` with the manual's codes (302 to 305,
       321, 322, 330, 331, 340).
     - **`scripts/modem_at.py`** (new): AT commands from Flipper OS's shell, each
       answer to its final result code, the "> " prompt and what follows it (a command
       starting with ">"), and URCs waited for (`wait:REGEX:SECONDS`). ModemManager
       reads the AT ports while it runs, and stopped it does not stay stopped: a
       request for it on D-Bus starts it again, and it reads the port again, taking
       half the answers (the first try of the check below). An app that wants the port
       masks it while it has it (`systemctl mask --runtime --now ModemManager`; then
       unmask and start it).
     - **Checked.** `linux_check --uboot` has a new check after log 169's:
       ModemManager masked, text mode lists log 169's echo; one sent (+CMGS, TP-MR 2),
       the air's echo told (`+CMTI: "ME",0`) and read (+CMGR, with +CSDH's fields);
       one written as a PDU (+CMGW) and sent from the memory (+CMSS, TP-MR 3), its
       echo told too; all deleted (+CMGD=0,4); ModemManager started again, no SMS.
       PASS (31, 483 s).

171. **The first contribution from outside: one's own build of the MCU firmware.**
     Cristóbal Tormo's PR #1 (cristobaltormo/FlipperOneEmu, `own-mcu-build`, 8c440a6,
     of 30 November): a firmware built from flipperone-mcu-firmware with a release
     preset never left the boot ROM.
     `run --uf2 build/<preset>/flipperone-mcu-firmware.uf2` made a flash with nothing
     in it, since `uf2.py` skipped partition-relative (`rp2350-arm-s`) blocks and only
     said so; and a release build is a try-before-you-buy image, which a normal boot
     skips. A recovery build (`-DFW_RECOVERY=ON`) is what `--uf2` wants.
     - **What it brings:** `uf2.py` refuses blocks it cannot place, naming the file
       and what to give instead. `run --uf2` with a build's `recovery.uf2` finds
       `flipperone-mcu-firmware.elf` beside it (`log`, `where` and `gdb` have its
       symbols; a warning if there is none) and the board in the build's
       `CMakeCache.txt` (`FW_TARGET`), which `firmware.json` keeps as `target`.
       `linux_check --mcu-update` refuses a recovery `.uf2` with no CI update image
       beside it. The README has "Your own MCU firmware".
     - **Merged with main's boards (d295e09).** It was written on 2d62f98, before log
       163's `run --board` and log 168's F0B1C2 unless told. The launcher's two
       conflicts, resolved: its `--target f1|f2` is `--board` with `--uf2` (refused
       until now), the board that firmware is for, whatever its build or name says,
       and `--board` alone is as before; `board_rev()` takes `firmware.json`'s target,
       else the build's `FW_TARGET` or its name's `-f1-` or `-f2-`, else, with its
       warning (once a run), f2's F0B1C2, the firmware's default.
     - **After it:** `smoke_test.py`'s `board_of()` reads the target too, and its
       `--board` goes with `--uf2`; the README's f1 recipe is the `f1-recovery`
       preset, which Flipper added on 30 November, after the PR was written (their
       #309).
     - **Checked.** Its claims against Flipper's tree: `FW_TARGET` a cache string, f2
       unless told; `FW_RECOVERY` makes `recovery.uf2` beside the ELF, and without it
       the image is TBYB. Flipper's CI recovery builds hold absolute blocks only, so
       they go through `uf2.py` as before. The launcher's cases one by one, 14 of them
       (CI's builds; a build directory for each target; a moved `recovery.uf2` with
       and without `--board`; `--board` against what the build says; a release `.uf2`,
       refused; devices from before the merge; none), each as meant. On devices, from
       a stand-in build directory (CI's `recovery.uf2` and ELF under a build's names,
       a `CMakeCache.txt` with its `FW_TARGET`): the smoke test from an f1 one, its
       board by its `FW_TARGET` (68 checks; the charger a BQ25792, as F0B0C1 has it),
       and from a moved `recovery.uf2` with `--board f1` (68; the missing ELF warned
       of); an f2 one's with `--linux`: `rev=f0b1c2`, F0B1C2's tree, `status` without
       a warning, the MCU's PC in `vPortSuppressTicksAndSleep` by the build's ELF,
       Flipper OS at its login in 81 s. Then every check: the smoke test on each board
       (68 and 68); `linux_check` (425 s), `--uboot` (483 s), `--mcu-update` end to
       end, which the PR had not run (170 s: the update image beside CI's recovery
       build, staged, started by the flash-update boot and bought), `--lora` and
       `--maskrom`; the SDR scene's, the Wi-Fi air's, AP's, WPA2's, EAP's, WPA3's,
       portal's and red-against-blue checks, and the Bluetooth air's: all PASS (19
       runs, 44 minutes).

172. **Flipper OS 2514: its mobile data connects by itself.** Flipper's builds since log
     155's: no new MCU firmware (dev-04122026-61fa6126 is still the newest on its server),
     and Flipper OS 2513 and 2514, past 2512. 2514 is 2513 built again from the same
     sources; against 2512, two of them moved, the build scripts and OP-TEE, and the
     kernel (7.4.0-rc5-g4d6b7247c3d2), U-Boot, TF-A, rkbin and FlipCTL are as they were.
     - **Its mobile data** (flipperone-linux-build-scripts 1ebbb67): NetworkManager's gsm
       profile is `cellular` now, in `cellular-vodafone-uk`'s place (Vodafone UK's APN,
       not autoconnected). It has no APN, so ModemManager connects with the one the
       network hands out at attach, and it autoconnects, so the data comes back by itself
       after a ModemManager restart, a modem reset or a SIM switch. The modem's model
       takes a call with no APN as it took one with (WDS's Start Network: IPv4, the IPv6
       half of the profile's ipv4v6 refused as before, cause 50), so with the modem and
       passt, Flipper OS has its data up from boot: its bearer connected, an address, the
       gateway answering through it.
     - **`linux_check --uboot` failed three checks on 2514.** It waited for the modem
       registered and found it connected: at boot, after its own call was hung up
       (NetworkManager dialled `cellular` again), and after W_DISABLE1#'s airplane mode;
       its waits for registered, there and after the SMS over AT's ModemManager restart,
       ran to their ends (the run 720 s). It now asks the image
       (`modem_data_by_itself()`: a gsm profile that autoconnects) and, where Flipper OS
       connects the data by itself and the modem has a network, expects connected: at
       boot; the data on Flipper OS's own connection (its address, the gateway through
       it; taken down, the modem registered and left so, as NetworkManager does not dial
       again a connection that was taken down; up again, connected); connected again
       after the airplane mode; and so the SMS check's wait. On 2512 and older, as
       before.
     - **OP-TEE** (BL32) moved on with OP-TEE's master (d92053d to 673ef9c); nothing of it
       showed, the boot as before. **OS-12** is still there: 2514's U-Boot is 2512's
       (2ff22e7d6bf1), as 2513's is.
     - **What Flipper has on the way** (flipperone-mcu-firmware, open): #333 reads the
       battery pack's info (ManufacturerInfo, MAC subcommand 0x0070: a magic, a version,
       the battery's type and its calibration's), which the gauge's model does not
       answer (it takes MAC commands and answers none), so the firmware would print it as
       unknown; #336 has every preset's build make a `recovery.uf2` and drops the
       `-recovery` presets and `-DFW_RECOVERY`, which the README's recipe and `--uf2`'s
       help will follow; #317 switches the link LEDs off when the host's power is cut.
       Flipper's tech specs now give the three models (flipperone-docs 253c4f9): 4 GB
       with 64 GB, 8 GB with 64 GB, 16 GB with 128 GB, LPDDR5 and UFS 2.2, as `run
       --memory` has them (log 149).
     - **Checked** on 2514: `linux_check` PASS (438 s, a first boot; its card is the one
       kept now); `--uboot` PASS (498 s; the modem at boot 5 s where it took 83, the
       airplane mode 8 s where 86, the SMS over AT 80 s where 150).

173. **The battery pack's info, from its gauge (ahead of the MCU firmware's #333).**
     Flipper's open PR #333 (gornekich/gauge-fw-versioning, 8d16988c) has the power
     service read, once at a start with the Linux side off, the 32 bytes of the BQ28Z620's
     ManufacturerInfo, which Flipper's packs carry in a layout of their own (the PR's
     `docs/BATTERY_INFO.md`: A5, a magic; 01, the layout's version; the battery's type,
     00 for a Thanksun-A2; its calibration's version, major and minor, 0.3 for it), and
     `device_info` prints them (`battery_version`, `battery_calibration_version`). The
     gauge's model took MAC commands and answered none.
     - **The gauge's MAC, as TI's BQ28Z620 has it** (`bq28z620.c`): a subcommand written
       to AltManufacturerAccess (0x3e; or ManufacturerAccess, 0x00), and its answer read
       from 0x3e on: the subcommand again, MACData (0x40, up to 32 bytes), MACDataSum
       (0x60: the bytes from 0x3e on, summed and inverted) and MACDataLen (0x61: the
       data's length and 4). ManufacturerInfo (0x0070) answers a Flipper One's pack,
       A5 01 00 00 03 and 27 reserved bytes (zeros here); the property
       `manufacturer-info` (hex, up to 32 bytes) gives another's. The other subcommands
       are taken and answer no data. The PR's read, as its driver makes it (the
       subcommand written; 2 ms; 0x3e and 36 bytes read back, the echo, the length and
       the sum checked), takes the model's answer.
     - **What the PR's firmware makes of it:** its CI build (`mcu-f2-recovery`, run by
       `run --uf2` as log 171 has it), after a cold start (`power reboot`, so that it
       starts with the Linux side off), reads the info without an error, then refuses it:
       "Gauge manufacturer data incorrect: 1", and `device_info` says `unknown`. Its
       check of the battery's type compares the layout's version with the number of types
       (`info->version >= PowerBatteryTypeCount`: 1 and 1), so no pack can pass it, a
       right one neither; its log line would name the type by the version too. Not
       reported (Kara's call); when #333 lands, the emulator's pack is what the firmware
       reads.
     - **Checked.** From Flipper OS (2514), the gauge read as the PR reads it
       (`i2ctransfer` on its bus 2, 0x55: the subcommand, then 36 bytes from 0x3e):
       `70 00 a5 01 00 00 03`, 27 zeros, `e6` (the sum) and `24` (36); Linux's own driver
       still reads the charge (80 %). The smoke test on both boards (41 s each) and
       `linux_check` (422 s) PASS. QEMU rebuilt; no QEMU patch.

174. **FlipCTL's Radio Detector, and BirriaSDR's newer builds, which the SDR does not run
     yet.** FlipCTL's Radio Detector (flipctl-slint f919a25, 4 December; in the
     catalogue as an AppImage) shows the air from 2.2 to 7.2 GHz as a spectrum and a
     waterfall, finds a signal by its level, and decodes Bluetooth advertisements and
     Wi-Fi beacons, on the Wi-Fi chip through BirriaSDR. In the emulator it installs from
     the catalogue, claims the chip, draws (its title, the channels, the cursor on
     2437 MHz) and stays at "Listening...": no samples come.
     - **Its BirriaSDR is a newer build, not published:** release-2026-12-04 (its
       `release.lock`: "BirriaSDR is not published"), past the v0.1.0-flipperone.3 that
       the model knows. Its library (218,464 bytes; flipperone.3's 147,584) has calls
       the old one has not: channels (both receive chains, `read_async_multi`), the
       chip's own Wi-Fi channel filter at 20 and 40 MSps, IQ and on-chip calibration
       (kept in a cache by `/etc/machine-id`), an LO offset and a frequency correction,
       raw register access, and commands to the ROM and the firmware (`mt_rom_command`,
       `mt_command`); the app tunes 2156 to 2610 and 4500 to 7200 MHz.
     - **What it downloads is MediaTek's own firmware:** 363,536 bytes for 0x00915000
       (SHA-256 01d451fc...), which is the first region of the Wi-Fi firmware
       `WIFI_RAM_CODE_MT7961_1.bin` (its other regions: 0x02015c00, 0x00404400,
       0xe0270000, 0x0). BirriaSDR's new builds run the vendor's firmware and drive the
       radio through it, where flipperone.3 booted a program of its own (1,664 bytes).
       The model knows a program by its SHA-256 and runs none other ("not one the model
       knows", under `-d unimp`).
     - **The FPV Receiver moved too:** since 2 December (flipctl-slint b069ab15) it
       bundles BirriaSDR release-2026-11-30; installed from the catalogue it starts, and
       its scan stays at 0 %. The checks still pass: `linux_check`'s SDR reads run the
       published flipperone.3 (`scripts/fetch_birriasdr.py`), as `sdr_scene_check` does.
     - **A trial, not kept:** the model told to take the new download as BirriaSDR's
       program, with flipperone.3's protocol, has the library restart it again and
       again: the protocol is not the old one. And since mt76's own firmware load sends
       the same bytes, that build took every device's Wi-Fi for BirriaSDR ("Timeout for
       initializing firmware"), until QEMU was built again from the source.
     - **What it takes:** the commands that BirriaSDR's new builds send the vendor's
       firmware (and the ROM), answered by the Wi-Fi model, which already plays that
       firmware for mt76; seen from the library's side, or read in BirriaSDR's source
       once Flipper publishes it. PLAN has it, open.

175. **The newest builds: the MCU's of 8 December, built anew and reading the battery's
     info, and Flipper OS 2515.** The MCU firmware dev-08122026-9c5a5f1a is two commits
     past dev-04122026-61fa6126; Flipper OS 2515 is past 2514 in its kernel, U-Boot,
     FlipCTL, build scripts and OP-TEE. The emulator runs both; every check passes.
     - **The battery's info (#333, merged reworked):** the layout of log 173 (A5, 01,
       the type, the calibration's major and minor, the rest zero), the type now
       checked against the types the firmware knows (the PR's slip of log 173 is gone),
       `device_info`'s four keys (`battery_type`, `battery_type_code`,
       `battery_calibration_major`, `battery_calibration_minor`; `n/a` without the
       info) and a boot log line, "Battery info: Thanksun-A2, calibration 0.3". Its
       protocol page is now `docs/protocols/BatteryInfo.md`. The emulated pack is read
       at a start with the Linux side off: the smoke test checks it after its `power
       reboot` (a Thanksun-A2, code 0, calibration 0.3, and the log line), on both
       boards; a firmware before #333 has no such keys, and the check says so.
     - **The firmware built anew (#336):** presets `f2-release`, `f2-debug`, `f1-release`
       and `f1-debug`, each in `build/<preset>/`; every build makes `recovery.uf2` beside
       the firmware (the try-before-you-buy bit cleared, `scripts/mcu_recovery_image.py`),
       so `-DFW_RECOVERY` and the `-recovery` presets are gone; reproducible builds. The
       ELF keeps its name (`flipperone-mcu-firmware.elf`) and `FW_TARGET` its cache
       entry, so `run --uf2` takes such a build as before, and the update server's file
       names are as they were. `docs/MCU_FIRMWARE.md`'s recipe (`cmake --workflow
       --preset f2-release`), the launcher's `--uf2` help and usage, and the messages of
       `uf2.py` and `linux_check --mcu-update` follow.
     - **Flipper OS 2515:** kernel 7.4.0-rc5-g8df480eda4e4 (the battery's charging range
       renamed `charge-range-celsius`; USB-C1 a 60 W adapter limit and an SPR AVS sink
       PDO; bq257xx without an OTG discharge current limit, which JEITA scaled, and with
       every USB type), U-Boot 75340132e0f9 (the same tree; OS-12 is still there),
       FlipCTL f130714f (updates of the boot menu, the recovery and the MCU in System
       Info, and no MCU update offered that it cannot take), the build scripts (MTP
       served as root with no user logged in) and OP-TEE.
     - **OS-06, OS-07 and OS-08 fixed upstream:** FlipCTL's 5G Modem app (flipctl-slint
       7578a82, 2 December) reads ModemManager over D-Bus. On 2515 with `run --modem`:
       the status bar says `5G`; the Signal page has the network (5G NSA), the band and
       channel (B3, 1850), the PCI (101), the cell ID (1A2B03), the TAC (2A1F) and the
       4G and 5G signal; the page shows the data's rates where `Link` was, and the
       Device page the module (Quectel RM520N-GL, its firmware, its IMEI) on "USB 3,
       M.2". Its "Carrier config" and "Config version" stay `-`: the modem does not
       answer those yet.
     - **Checked**, one after another (43 minutes): the smoke test on f2 and f1 (41 s
       each, the battery's info read on both); `linux_check` (442 s, a first boot of
       2515, its card kept), `--uboot` (502 s), `--mcu-update` (163 s, the new build's
       update image), `--lora` (211 s), `--maskrom` (16 s); the SDR scene's (84 s); the
       Wi-Fi air's, AP's, WPA2's, EAP's, WPA3's, portal's and red-against-blue checks
       (95 to 151 s); the Bluetooth air's (183 s): all PASS.

176. **Flipper OS 2516: the charger's ADC in Linux, and the charger's temperature
     ranges.** Flipper OS 2516 is past 2515 in its kernel, U-Boot and build scripts; the
     MCU firmware is still dev-08122026-9c5a5f1a, and FlipCTL f130714f. The emulator
     runs 2516 as it was; for what its kernel now reads, the charger gets its JEITA
     ranges, and `linux_check` checks them.
     - **The kernel, 7.4.0-rc5-g350285a11b26:** the bq257xx driver gives the charger's
       ADC to IIO (`bq25798`, or `bq25792` on F0B0C1: VBUS, IBUS, VSYS, TS as a part of
       a 5 V REGN, the die's temperature), and the device tree puts iio-hwmon on four of
       them and an NCP15XH103 (ntc_thermistor, 5.23 kΩ up from REGN, 31.6 kΩ down) on
       TS. The charger's health now has the battery's temperature range (STATUS4: cool,
       warm, hot, cold), and three new properties report its regulation loops
       (`input_current_regulation_active`, `input_voltage_regulation_active`,
       `thermal_regulation_active`: REG1B to REG1D, read when asked). It turns the input
       current optimizer on for a source without a USB PD contract. USB-C1 sinks 15 W,
       and has three more capability sets (charging only, from a supply of up to 15, 12
       or 9 V). The emulated charger already answered all of it: on the battery at
       25 °C, VBUS and IBUS 0, VSYS 7954 mV (the INA219: 7952), the die 30 °C, the
       thermistor 25.08 °C (the gauge: 25.1).
     - **U-Boot 0095ca0bfcb5:** its copy of the device tree brought up to the kernel
       branch's, the next build's battery zone (below) and all; OS-12 is still there.
     - **The build scripts:** IIO HWMON and NTC thermistor drivers, the R8169 PCIe NIC
       driver, firmware for Realtek's Wi-Fi modules.
     - **The charger's temperature ranges (`bq2579x.c`):** STATUS4 was always 0 (normal).
       TS now sets the JEITA comparators at the datasheet's thresholds (SLUSDV2C 6.5, as
       parts of REGN, each with its hysteresis): VT1 73.3 % rising, 72.0 falling (cold);
       VT2 as TS_COOL has it (71.1, 68.4, 65.5 or 62.4 % rising); VT3 as TS_WARM has it
       (48.4, 44.8, 41.2 or 37.7 % falling); VT5 34.2 % falling, 35.5 rising (hot). With
       the board's divider and the NTC (β 3380), cold is below about 1.5 °C and hot
       above about 60.7. STATUS4 has the range and FLAG3 each change of it (INT as the
       masks let it); TS_IGNORE, none. Cold and hot stop the charge (CHG_STAT: not
       charging); cool charges with JEITA_ISETC's part of ICHG, warm with JEITA_ISETH's
       and VREG less JEITA_VSET's offset, or not at all where those are 0. Flipper OS's
       driver sets them from the battery's node (alerts at 15 and 45 °C, charging from 0
       to 60, 620 mA below 15 °C, 1.55 A and 8.2 V above 45): TS_COOL 15 °C, TS_WARM
       45 °C, 20 % when cool, 40 % and VREG 600 mV lower when warm. The MCU firmware's
       defaults (10 and 45 °C) keep the smoke test's 40 °C normal.
     - **Checked in Linux (`linux_check`, three checks, 25 s):** the ADC on the battery
       (above); a charger in: VBUS 5000 mV, IBUS 3000 mA, the input current held
       (`input_current_regulation_active` 1), 1284 mA into the battery; then the panel's
       `ambient`: 10 °C cool, 620 mA; 50 °C warm, 226 mA (the lowered VREG's taper);
       65 °C hot and -5 °C cold, not charging; 25 °C good, charging again. The
       thermistor stays within 1.5 °C of the gauge (-5.93 °C against -4.9 at -5: the
       NCP15XH103's table against the model's β). A build before 2516 skips them, and
       says so. The check of the TSADC's six zones now leaves out a `battery-thermal`
       one.
     - **The next build:** Flipper's kernel branch has, since 2516, the charger as a
       thermal cooling device (ten states, each a tenth of the battery's maximum charge
       current off: ICHG, which the emulated charger follows), a `battery-thermal` zone
       on the thermistor (passive trips at 40, 42 and 44 °C), and the Ethernet MAC's DMA
       stopped at shutdown.
     - **Checked:** first `linux_check` on the emulator as it was (454 s, a first boot of
       2516, its card kept: PASS); then, with the ranges and their checks, one after
       another (43 minutes): the smoke test on f2 and f1 (41 s each; at the smoke test's
       40 °C the charger still says normal); `linux_check` (450 s), `--uboot` (504 s,
       OS-12 still), `--mcu-update` (166 s), `--lora` (213 s), `--maskrom` (15 s); the
       SDR scene's (86 s); the Wi-Fi air's, AP's, WPA2's, EAP's, WPA3's, portal's and
       red-against-blue checks (99 to 155 s); the Bluetooth air's (175 s): all PASS.

177. **MCU firmware dev-09122026-d3422c98 and Flipper OS 2517: versions, slot B, and the
     charger as a cooling device.** Two of the three open pull requests of log 176 were
     merged on 9 December, and both builds moved on. The emulator runs both as they
     are. `--mcu-update` follows the new versions, two checks are new, and two checks
     that a loaded machine broke are sturdier.
     - **The MCU firmware, dev-09122026-d3422c98:** #342 has the recovery `.uf2` erase
       slot B's header (16 blocks of 0xFF at 0x10782000, absolute), so that B cannot
       outrank the slot A it writes. #343 takes the version from a git tag (X.Y.Z or
       X.Y.Z-rcN) into the picobin version item, MAJOR << 8 | MINOR and PATCH << 8 |
       STAGE (N for -rcN, 0xFF for a release); an untagged build is 0.0.0, below every
       release, where the builds before it were 0.1.0. The updater's patch registers
       (0xF00A, 0xF00C) hold PATCH << 8 | STAGE; the CLI's banner and the desktop show
       the version alone (`[A] dev-09122026-d3422c98`). #344 checks a tag against the
       release branches, #346 dates a build by its commit.
     - **#342 in the emulator:** a device on the new recovery (slot A, untagged), and
       the older build (dev-08122026, 0.1.0) written to slot B over PICOBOOT: the boot
       ROM boots B. The new recovery loaded without its 16 erase blocks: B still boots,
       its 0.1.0 above A's 0.0.0. The recovery as published: B's first sector erased,
       A boots. The boot ROM is the RP2350's own, so the choice is its.
     - **`--mcu-update`** wanted a version other than 0.0.0; it now wants the image's
       own, its picobin version item read from the `.uf2` (the image's block, not the
       partition table's, which has a version of its own), as Flipper OS prints it:
       its kernel's way (the patch register whole) or its `mcu-fw-version-rc`
       branch's since 10 December (X.Y.Z, -rcN). `docs/MCU_FIRMWARE.md` says how the
       slots and versions go, and names CI's artifact as #336 has it
       (`mcu-f2-firmware`, the recovery `.uf2` inside).
     - **#345 (open), the CLI moved to fbtng-corelibs:** its CI build (b2cc8b28, on dev
       before #342) passes the smoke test on both boards (41 s each). On the UART,
       `exit` and Ctrl+D no longer end the CLI ("could not find command `exit`"; on
       dev, `exit` leaves the UART's CLI silent until the MCU restarts), and `help`
       lists no `exit` and no manual's link. On USB, `exit` and Ctrl+D still end the
       session, and a new connection gets the banner. Each answer now ends with a
       colour reset (`ESC[0m`), which a terminal hides.
     - **Flipper OS 2517:** the kernel (3f22a88c3dcc) has what log 176 expected. The
       charger is a cooling device (ten states, each a tenth of the battery's 3.1 A
       off ICHG), and a `battery-thermal` zone on the thermistor, polled every 30 s
       and every 5 s past a trip, has five passive trips from 40 to 44 °C (hysteresis
       1 °C), each bound to the charger at a fixed state (1 to 5): ICHG half at
       44 °C, ahead of the charger's own warm range. The Ethernet MAC's DMA stops at
       shutdown. U-Boot (d799c067ba1b) is rebased on v2027.01-rc4, and its board code
       can pick a Falcon payload (SPL booting Linux through TF-A) by the MCU's SARADC
       VIN1 level; this image's SPL loads U-Boot as before, and OS-12 is still there.
       FlipCTL (ada2dfaa) has a USB-C charging policy (PPS, or a capped fixed supply,
       from a USB PD source: idle with the emulator's charger, which has no PD) and
       lends the Wi-Fi as a new monitor interface.
     - **Checked in Linux (`linux_check`, two checks, 34 s):** the zone on the
       thermistor (within 1.5 °C of the gauge), its five trips each bound to the
       charger, ten states, none taken at 25 °C, ICHG 3.1 A; at 42.5 °C the
       thermistor reads 42.8 °C: state 3, ICHG 2.17 A, the battery still charging;
       back at 25 °C, state 0, ICHG 3.1 A. The charge itself stays at 1282 mA: the
       emulator's charger (5 V, 3 A) holds it under every state's ICHG (1.55 A at
       state 5). A build before 2517 skips them, and says so.
     - **A loaded machine:** while the checks ran, this PC's swap was full and its I/O
       pressure (PSI, some) 80 to 93 %, from other programs; most checks ran slower
       than on 9 December, up to 35 %. Two failed, both on timing:
       - `wifi_eap_check`'s sniffer heard 288 frames, the clients' protected data
         among them, but none of their EAP: it started its listening after they had
         authenticated, the medium started 2 s after the sniffer whatever its Python
         took to start in the guest. It failed so on 2516 too, with dev-08122026's
         MCU firmware (the builds it passed on, on 9 December). `wifi_sniff.py` now
         prints `listening IFACE` once its socket is open, and `wifi_eap_check` and
         `wifi_wpa3_check` start the medium only then (`wifi_air_check.sniffing`):
         both PASS (146 s, 185 s), the I/O pressure at 92 %.
       - `--lora`'s text to the channel: the bot's answer came, but the module never
         took the repeater's flood for its implicit ack (`nak MAX_RETRANSMIT`). The
         air's repeater flooded a packet once; Meshtastic's FloodingRouter floods
         again when the sender sends it again, its hop limit still its hop start (the
         ack lost), and now the repeater does too (`lora_air.py`). It did, at each of
         the module's sends, and the module heard none of those floods while it heard
         the bot's text between them; it sent the mesh's earlier broadcasts on 45 to
         51 s late. Its emulated RP2350 runs far behind the air's time on a machine
         this loaded. With the second flood, one run in two passed (213 s).
     - **Checked:** the new MCU build's smoke test on both boards (41 and 42 s);
       `linux_check` on 2517 as it was, then with the checks (618 s, a first boot of
       2517, its card kept: PASS). Then, one after another (50 minutes): the smoke
       test on f2 and f1 (46, 47 s); `linux_check` (577 s), `--uboot` (572 s, OS-12
       still), `--mcu-update` (218 s), `--maskrom` (15 s); the SDR scene's (99 s);
       the Wi-Fi air's, AP's, WPA2's, WPA3's, portal's and red-against-blue checks
       (119 to 180 s); the Bluetooth air's (187 s): PASS. `--lora` and
       `wifi_eap_check` as above; after the sniffer's change, the Wi-Fi air's and
       red-against-blue checks again (159 s, 158 s): PASS.

178. **A USB PD charger in the USB-C port: the FUSB302's PD, a charger at the cable's
     other end, and FlipCTL's charging policy at work.** Flipper OS 2517's FlipCTL steers
     a USB PD source (log 177), and acts only while the port sinks from one; the
     emulator's chargers spoke no PD. The panel's `usb 3` plugs in one that does.
     - **The FUSB302 (`usb_c.c`)** has its PD side now. Writes to FIFOS fill the TX FIFO
       with the datasheet's tokens (SOP's K-codes, PACKSYM and its bytes, JAMCRC, EOP,
       TXOFF), and TXON in a token's place starts the transmitter, as Flipper's driver
       has it (CONTROL0's TX_START too). The packet goes out on CC1 at 300 kbit/s; the
       partner's GoodCRC lands in the 80-byte RX FIFO with I_TXSENT; without one,
       AUTO_RETRY sends it N_RETRIES times more, 1.1 ms apart, then I_RETRYFAIL. What the
       partner sends lands in the RX FIFO (token 0xE0, header, data, CRC-32) while the
       receiver listens on CC1, I_CRC_CHK for each; AUTO_GCRC acknowledges it
       (I_GCRCSENT) unless the chip takes it for a GoodCRC (a control message of type 1
       in its low four bits: Get_Source_Cap_Extended, which Flipper's driver acknowledges
       itself). Hard Reset signaling goes both ways (SEND_HARD_RESET and I_HARDSENT;
       I_HARDRST), TX_FLUSH, RX_FLUSH and PD_RESET empty the FIFOs, and MEASURE's
       comparator reads VBUS (MDAC × 420 mV: the driver's vSafe0V check) or the CC. VBUS
       is apart from the Rp, as a hard reset takes it and leaves the Rp; toggling ends on
       a source only as a DRP or a sink.
     - **The charger (`usb_pd.c`, new):** a wall charger, a source only, PD 3.0. Its Rp
       at 3 A (SinkTxOk), 5 V, its Source_Capabilities every 150 ms until one is
       acknowledged, and after 50 no PD until a hard reset. A Request gets an Accept, the
       supply moves (25 ms and 10 ms a volt), PS_RDY; one for what it does not offer, a
       Reject. PPS: the voltage asked for in 20 mV steps, the current asked for its
       limit, and a Request at least every 15 s or a hard reset (tPPSTimeout).
       Get_Source_Cap, Soft_Reset, Get_PPS_Status (its PPS_Status), a NAK to Discover
       Identity, Not_Supported to the rest. A hard reset either way: VBUS off 30 ms after
       it, back 760 ms later. A new offer goes at once under SinkTxNG (or once a contract
       being made is). It waits 100 ms for a Request: tSenderResponse's 24 to 30 ms
       relaxed, as TCPM relaxes its own to 60, for a kernel the emulator runs slower than
       its clock. The panel's `pd OFFER` sets what it offers (60 W unless told: 5, 9, 15
       and 20 V at 3 A, PPS 3.3 to 11 V and 3.3 to 21 V at 3 A), and it reports back as
       `pd offer`, `pd contract`, `pd event` and `pd error` (docs/PANEL_LINK.md). The
       window's Device > The USB-C port has it (Ctrl+Alt+U) and five offers to pick from.
     - **The BQ25798 (`bq2579x.c`)** follows a contract without a new plug-in
       (bq2579x_vbus()). It sets VINDPM itself when a source plugs in (0.7 V below VBUS,
       1.4 V from 7 V up, as Flipper's driver says the chip does; 3.6 V again unplugged)
       and regulates to it (VINDPM_STAT). VAC_OVP (26, 22, 12 or 7 V) stops its converter
       (FAULT_STATUS_0's VAC1_OVP: the BQ25798 starts at 7 V, and the driver writes 26).
       The PD charger's cable has 100 mΩ, VBUS at the chip falling with IBUS. The
       converter's efficiency is no longer a flat 90 % but, as assumed in the shape of
       the datasheet's curves, 96.5 % as a buck just above the battery, 94 % in
       buck-boost and 93 % and less as a boost: where FlipCTL aims is where the model
       loses least.
     - **In Flipper OS 2517** (the kept card): plugged in at 87.8 s, TCPM had a fixed
       20 V at 3 A 0.65 s later (its sink capabilities take the most power), FlipCTL put
       the port on PPS at 20 V a second later, and 3 s after that at 11.12 V: VBUS
       10.85 V at the charger (the cable's 0.27 V at 2.71 A), the battery taking its
       whole ICHG (3.1 A), neither input loop active, as the policy wants it (10.88 V
       carries the 29.4 W at 2.7 A, 90 % of the contract's 3 A; it sat 32 mV below,
       inside its 60 mV dead band), and a Request every 5.2 s. At 42.5 °C (state 3: ICHG
       2.17 A) the battery took 2.17 A, where the 5 V charger's input held it to 1282 mA
       (log 177), and FlipCTL lowered its request to 9.38 V, VBUS 2 mV above its floor
       (the battery and 0.7 V). A 45 W charger of fixed supplies alone, offered while PPS
       held: TCPM took its 20 V at 2.25 A, and FlipCTL capped it at 15 V after its 10 s,
       through capability set pd3, TCPM asking for 15 V at 3 A. Pulled out: FlipCTL idle,
       the port back on pd0. FlipCTL stopped (SIGSTOP): the charger hard reset 15.000 s
       after the last Request, TCPM had 20 V again 1.14 s later, and FlipCTL, resumed,
       took PPS again after its 30 s. Plugged in at power-on: 50 capabilities unanswered
       by 7.9 s, TCPM's hard reset at 9.6 s, a contract at 10.7 s.
     - **`linux_check`'s PD checks** (new, after the plain charger's: run first, their
       faster charge left the battery too full for the warm range's check, its lower
       charge voltage reached): the contract and partner, the input limit; FlipCTL on
       PPS, steady, no input loop, the battery at its ICHG (or in its CV phase, near
       full), a Request every 5 s and no hard reset; at 42.5 °C the zone's ICHG taken, at
       a lower voltage; the 45 W charger capped through a capability set; pulled out,
       pd0. A build before 2517 skips FlipCTL's, and says so. `smoke_test.Panel` keeps
       the `pd` lines.
     - **OS-04, fixed upstream:** FlipCTL finds the USB-C port by its connector's label
       (flipctl-slint b20a622, 9 December), in 2517: its charging policy works USB-C1's
       port above. 2517's kernel registers the FUSB302's port first now (`port0`,
       USB-C2's `port1`). docs/FIRMWARE_BUGS.md has it.
     - **Checked:** the smoke test on both boards, with a new check of the PD charger
       with the MCU alone (5 V, nothing asking it for more; VBUS under 5 V by its cable's
       drop, the battery charging): 45 and 47 s. `linux_check` with the PD checks
       (587 s), `--uboot` (516 s), `--mcu-update` (186 s) and `--maskrom` (16 s): PASS,
       on this PC still loaded (its swap full, I/O pressure about 90 %). The Wi-Fi,
       Bluetooth, SDR and LoRa checks touch nothing of this and were not run again. The
       PD checks first ran apart, from a boot with the charger plugged in at power-on:
       their state's reader tripped on the other port's missing connector label (a
       redirect's error in its output), and run before the plain charger's they left the
       battery too full for its warm range, as above; both fixed.
179. **Flipper OS 2522: its first profile renamed Basic, the suite on it, and the power
     monitors that the MCU and Linux both set up (FW-07).** Four nightly builds came
     after 2517 (2518 was a branch's test build), with nothing for the emulator to
     model; but what the fetch takes unless told was renamed.
     - **What moved:** 2522 is 2520's and 2521's but for OP-TEE. Its kernel,
       7.4.0-rc6-gdca9d97fa144, is 2517's patches rebased on rc6: of the drivers of the
       emulated parts only the NAU8822's changed (a NAKed reset write is tried once
       more, since a codec powered below its I2C pull-up's voltage NAKs its first
       access; the PLL's settings cleared when it stops; its supplies managed), and the
       model answers every access, so nothing for it. Flipper's device trees and the
       RK3576's are 2517's. FlipCTL dfb60940 has a `bt-le` claim for apps, a System
       Update tab in its remote view, and its update channels and installers from the
       update directory; U-Boot is 2517's (d799c067: OS-12 still, docs/FIRMWARE_BUGS.md
       has 2522 now). The MCU firmware has no build past dev-09122026-d3422c98; its #351
       (open) proposes FW-05's fix, with the same cause.
     - **The profiles renamed:** the build scripts' 8c0b63cf (10 December): Minimal is
       Basic (`@Basic`, its boot entries `900-flipperos-Basic-*`, first in the menu, the
       one that boots by itself), Desktop is Desktop Computer
       (`800-flipperos-Desktop-Computer-*`), and No Graphics is gone (Basic with Video
       Out off). `scripts/fetch_os.py` took Minimal unless told, which 2519 on does not
       have: it takes Basic now, or Minimal where an image has no Basic. On 2522 it took
       Basic; 2517, fetched again from its kept image, took Minimal, its `os.json` byte
       for byte as before. `linux_check` picks U-Boot's entry by `os.json`'s profile, so
       it follows.
     - **The suite on 2522 and the MCU firmware of 9 December:** `linux_check` PASS in
       643 s (a first boot, 96 checks; its card kept), `--uboot` 531 s, `--mcu-update`
       167 s, `--lora` 210 s, `--maskrom` 16 s, `sdr_scene_check` 82 s, the Wi-Fi checks
       (air 129 s, AP 95, WPA2 113, EAP 125, WPA3 187, portal 136, red and blue 146) and
       `bt_air_check` 200 s; the smoke test 46 s on F0B1C2, and on F0B0C1 one run of
       seven failed (below). Before the sync, on 2517 with the PC quiet: `--lora` PASS
       in 257 s, the check that log 177's loaded PC had failed once.
     - **FW-07, the power monitors set up twice:** the main bus's five INA4230s are
       Linux's in the device tree, and its `ina4230` driver set them up at its probe.
       The MCU CLI's `power consumption`, run while Flipper OS runs, sets them up again
       from its own table: CONFIG1 (64 samples where Linux set 4), CONFIG2 and every
       CALIBRATION. Read by Linux before and after (its hwmon, and the chips' registers
       with `i2ctransfer -f`): `vcc_3v3_control` 40 mA, then 27 (the tree's full scale
       4 A, the MCU's 6 A: its calibration 0x1043, then 0x0ade); `vdd_0v75_s3` -2 mA,
       then -1 (0.3 A and the 4× gain range in the tree, 0.5 A and the 1× range in the
       MCU's table); the other channels as before but for rounding. Linux logs nothing:
       its driver looks again only at a reading of 0 with a calibration of 0.
       docs/FIRMWARE_BUGS.md has it as FW-07.
     - **A hang, once:** the F0B0C1 smoke test's `otp program OTP1` printed "Programming
       OTP..." and then nothing for 60 s, and the CLI answered no more; after the
       restart, page 3 (block 1) read locked and pages 16 and 17 (the white label) not,
       so the firmware stopped between the block and the label. One run of seven of the
       whole test that day; the six after it passed, and 15 new devices that only
       programmed their OTP did so in about a second each. The run's device went with it
       (`--keep` keeps it only after its BOOTSEL start). Open: a watch that keeps a
       device whose programming stalls, and where its cores are then.
     - **72ced25 (11 December), without an entry until now:** `scripts/wifi_air.py
       --client-probe SSID`, from POMEGRANATE's work: a client that probes for one
       network by its name and joins it only when that SSID is offered open, as a device
       that remembers a network does, for a Karma or MANA responder to answer; the other
       clients still probe with no name.
     - **firmware/os:** builds 2514 to 2516 removed, nothing used them (`fetch_os.py
       --build N` fetches one again); 2501, 2505 and 2512 stay for the devices made from
       them (`qp`, `app1`, `linux-3500276`: a direct boot takes a build's kernel, and
       the card has that kernel's modules), and 2517 as the build before.
180. **Flipper OS 2529 and MCU 0.2.0: the headset's mic bias, what a loaded PC did to
     the USB, the I2C and the charger, the OTP's crash found (FW-08), and a microphone's
     volume applied twice (OS-13).** Seven nightly builds came after 2522, and Flipper's
     first release of the MCU firmware since 0.1.0.
     - **What moved:** MCU 0.2.0 (18 December) is dev-09122026-d3422c98's source, file
       for file, with a tag; it is on the update server in a folder of its own, as its
       candidates and Flipper's branch builds are, which `fetch_firmware.py` did not
       look at: `--build 0.2.0` takes a release's, `--list` names them. 2529's kernel,
       7.4.0-rc6-g008639948085, differs from 2522's in the emulated parts' drivers only
       by the headset (below); U-Boot is the same (d799c067). FlipCTL's repository is
       `flipctl` now, its apps in `flipctl-apps`. The images have no
       `/flipperone-testing` any more, and a UCM profile for the sound card, "Flipper
       One NAU8822" (its ALSA id is still NAU8822): below.
     - **The headset:** since 2529 the jack is a driver of its own
       (`flipper-one-headset`, an auxiliary device of the sound card) and not an input
       device of the MCU's: on a plug, which the MCU reports, it turns on the NAU8822's
       microphone bias, "The MCU senses the headset mic line, biased by the codec". The
       model had that line biased always. Now the codec drives it (`nau8822_micbias`:
       R1's MICBIASEN, off at reset; R44's MICBIASV and R58's MICBIASM, 0.9 × 3.3 V at
       the defaults, by the datasheet), and a headset's microphone records only with it.
       So with Linux off the MCU sees a plug and no mic, as the smoke test has it now;
       on 2529 it sees the plug, Linux turns the bias on, and the mic follows 0.8 s
       later. `linux_check` has a check of it: the plug, the mic, the volume button held
       and let go, as Linux's input device gives them.
     - **The microphones' volume, twice (OS-13):** by the new profile PipeWire has the
       codec's input gain (its PGA) for the microphones' volume, and at 100 %, where it
       starts, that is +35.25 dB: `linux_check`'s tone clipped. It sets the gain to the
       codec's default, 0 dB, for its recordings now, and records through PipeWire too.
       On the way: once the volume is changed, PipeWire gives it twice, by the codec and
       once more in software (0.3, +3.88 dB, came out at +7.62; 20 dB more at most),
       since the profile's microphones are mono and the PGA's control is left and right:
       its mixer code sets the control, then reports 0 dB for the mono channel. With
       left and right positions in the profile it is given once. docs/FIRMWARE_BUGS.md
       has it.
     - **The haptic driver:** the DRV2605L gives an LRA's resonance period (0x22) once
       it has run: 43 steps, 236 Hz, from the drive time Flipper measured on theirs. The
       firmware's #358 calibrates by it and logged an error without.
     - **USB, on a loaded PC:** the PC that ran this had a load of 40 to 80 on its 16
       threads that day, and the smoke test lost the MCU's USB now and then. Two causes,
       both the host model's (`usb_host.c`): it gave up for good on the first request
       without an answer (the firmware takes its new address a little after
       SET_ADDRESS's status stage, and the host allowed 2 ms), and it sent the first
       request 10 ms after the bus reset whether the CPU had taken the reset or not; the
       boot ROM, which had not, lost it, and the host asked for the answer for ever
       (274,397 times, in the one looked at). Now it allows 10 ms after SET_ADDRESS,
       waits up to half a second for the CPU while it enumerates, gives a request 5 s,
       and starts again from a bus reset, four times in all, as Linux's hub driver does.
     - **The link's I2C, the same:** a host's write to the MCU that came whole before
       the emulated CPU ran showed it a START and a STOP at once. The firmware's driver
       takes that for the last transfer's STOP and a new START, and from then on it
       applied each write when the next one came. The slave's model (`rp2350_i2c.c`)
       shows a STOP once the CPU has taken the START and the bytes before it, and a
       START once it has taken the STOP, SCL held meanwhile, 10 ms at the most. Host
       writes right after the firmware's start: 0 of 4 runs applied before, 9 of 9
       after.
     - **The USB PD charger, the same:** it gave the kernel 100 ms for its Request, and
       hard reset without one. At a load of 28 the kernel took longer, again and again:
       46 hard resets in a run, and FlipCTL, whose switch to PPS failed meanwhile
       ("Transport endpoint is not connected"), stayed on a fixed supply. `usb_pd.c`
       gives 250 ms now, from when the port's chip has had its message read, for which
       the CPU has 5 s.
     - **The checks, on a loaded PC:** their limits were in the PC's seconds, and one
       run's steps took up to 15 times as long. They count the seconds the emulator had
       now (`smoke_test.pace`): the kernel says for each thread how long it ran and how
       long it waited for a CPU (`/proc/PID/task/TID/schedstat`; over that run, 4,789
       and 7,029 s). On an idle PC nothing changes. Also: a kernel message in the middle
       of a terminal escape hid a command's answer from the console's reader (dw_mmc's
       "Interrupt latency" warning, 1,133 times in that run), which takes the kernel's
       messages out before the escapes now; the monitor's listener waits for the laptop
       to join, however late it starts, and in `wifi_redblue_check` blue listens before
       red attacks; a tone's frequency is its median period's, which a gap in the sound
       does not move; and after an rfkill Bluetooth has to stay powered, since
       `bluetoothctl` shows the controller that left for a moment more. And one boot
       through U-Boot stopped in systemd's emergency mode: the card showed up later than
       its 90 s (the launcher's own command line has 300). `linux_check` presses Enter
       there, as it asks, and the boot goes on; docs/BOOTING.md says so too.
     - **FW-08, the hang of log 179:** `otp program` had stopped partway once in seven
       runs, not understood. It is a crash: the boot ROM's OTP code sets the redundancy
       coprocessor's step counter and checks it after a wait, and another thread's flash
       write (a setting saved), through the ROM too, sets it meanwhile. With settings
       saved during the programming 7 of 8 runs crashed; without, 17 of 17 went through.
       docs/FIRMWARE_BUGS.md has it, and Kara had it reported: flipperone-mcu-firmware's
       issue 367, the first of these bugs that is. The smoke test lets the firmware's
       start settle for 4 s before it programs.
     - **Flipper's open pull requests:** their branch builds through the smoke test:
       #345 (unified CLI), #348 (the settings' store), #349 (toolchain) and, with the
       haptic driver's period, #358 pass. #337 (the OTP's layout) refuses the test's
       block, whose layout it changes: the test follows when it is merged. #141 (USB PD
       on the MCU, a draft; its runs were stopped before the end) negotiates 20 V with
       the emulated charger, on the FUSB302's model as it is; what failed until then are
       the checks that expect 5 V and the old driver's log lines. #278 (approved) fixes
       FW-03.
     - **Trying a build while devices run:** `FLIPPERONEEMU_QEMU` names another QEMU
       binary for the launcher (docs/DEVELOPING.md).
     - **The checks:** `linux_check` on 2529 and MCU 0.2.0 PASS in 858 s (a first boot,
       98 checks; its card kept), the smoke test 51 s on each board, `--maskrom` 17 s,
       `--mcu-update` 504 s, `--uboot` 1,382 s (OS-12 still; one of its boots needed its
       Enter), `sdr_scene_check` 211 s, the Wi-Fi checks (air 275 s, AP 203, WPA2 225,
       EAP 359, WPA3 436, portal 229, red and blue 804) and `bt_air_check` 331 s, at
       loads from 5 to 94: up to 5.5 times as long as log 179's. `--lora` failed at a
       load of 20 as log 177's did, the bot's ack to a direct message lost on the way:
       older than 2529, and the next entry's.
181. **The LoRa module's lost messages: a register read under QEMU's lock 125,000 times
     a second (patch 0032), and a radio that waits for its CPU.** `linux_check --lora`
     had lost an ack or an answer now and then since log 177, put down to a loaded PC. A
     quiet one did it too: of 24 messages sent one after another on one device, 12 to
     the channel and 12 direct ones, 4 failed, and a message took 54 s on average (with
     the radio keeping what comes late, below, already).
     - **What it was:** in a trace of the SX1262 the module's CPU left a packet it had
       received for 14 s, for 30 s, once for 48 s. The module's GPIO registers showed
       its interrupt taken, and FreeRTOS's lists and stacks, read through QEMU's
       monitor, its main task at work all the while: Meshtastic writes its log to the
       USB serial port a character at a time, each through a mutex and TinyUSB
       (`SerialUSB::write` under `log_to_serial`), and FreeRTOS's SMP port reads SIO's
       CPUID (which core am I) several times in each critical section. The two cores
       read it 125,000 times a second, 70 % of all their register accesses, each under
       QEMU's big lock, and waited for that lock 60 to 90 % of a CPU between them.
     - **The register:** `rp2350_sio.c` reads CPUID with no lock and takes it for the
       rest. QEMU has a flag for such a region (`memory_region_enable_lockless_io`), but
       its TCG path did not look at it, and made each access that was not its
       translation block's last twice over: patch 0032. The main MCU reads the same
       register.
     - **The radio (`sx1262.c`):** what came while it was not receiving was lost, though
       on the device it would have been receiving again in a few milliseconds; here that
       took a second after each packet sent, and more on a loaded PC. Now it hears a
       packet whose preamble still has 6 symbols to go, as the chip does. What comes
       once it was done (TxDone, RxDone, a CAD, a timeout) it keeps until its CPU has it
       receiving again, 8 packets for up to 30 s, and for a second what comes while it
       stands by or sleeps, since Meshtastic resets its AGC by a nap now and then. And a
       packet it received whole after its CPU had read the one before, and before it
       started the next receive, is handed over again: the firmware clears the
       interrupts at that start, and with them went one never looked at. What comes
       while it sends is lost still.
     - **The mesh (`lora_air.py`):** its nodes wait until the channel is free of a
       module's packet too, as Meshtastic's look for activity before they send: the
       bot's answer had gone out over one.
     - **Its check:** `lora_mesh.py send --answer WORDS` listens until the message is
       acknowledged and an answer with these words has come, or it is refused;
       `linux_check --lora` gives it 180 s where it had waited 45 and 50 s whatever
       came, and sends a direct message again that was refused for want of the bot's
       key.
     - **Messages one after another:** with the register read free of the lock 24 of 24,
       21 s each on average (load 5). With other work beside it (load 8 to 40) 25 of 30,
       and with the emulator held to 4.5 CPUs (`systemd-run --user --scope -p
       CPUQuota=450%`: a busy PC without busying one) 22 of 23, the trace of that one
       showing the packet cleared unread. With that mended, held so and at loads of 14
       to 42, 21 of 23: the other two the module gave up by itself, its retries over
       before it came to the acks.
     - **The charger, again:** at a load of 40 the kernel took over 5 s to read the USB
       PD charger's capabilities. `usb_pd.c` gives 15 s for that now, and a second for
       the Request after it; and `linux_check` counts the hard resets of a standing PPS
       contract alone, which are the ones FlipCTL's asking again every 5 s is to
       prevent. Its SDR read asks for 100 packets in 3 s, not a million samples: how
       many come, the PC decides.
     - **The checks:** `linux_check` 964 s (from the kept card, 98 checks), the smoke
       test 72 s on f2 and 80 s on f1 at a load of 20, `--lora` 225 s: PASS. `--lora`
       had passed four times in four before the packet cleared unread was handed over
       again, too: twice as it is, once held to 5 CPUs (428 s) and once to 3.5 (502 s),
       where without the register's change it had failed both times.
182. **A module of one's own on the GPIO header (`run --module`): a USB hub, a HackRF
     Pro, a Proxmark 5, a GNSS receiver, and an RP2350 that switches them, at the pace
     of a real USB 2.0 port.** The header took one USB device, the LoRa module. It takes
     a module as its builder describes it now, so that the module's software, and
     whether its devices fit through the port, can be tried before there is hardware
     ([MODULES.md](MODULES.md)).
     - **The module (`gpio_module.c`):** a JSON file has a hub (a USB2514B, which
       `sl6341.c` is too: 0424:2514, a transaction translator a port) and up to four
       devices: the models below, any USB device of QEMU's (a real one of this PC's
       through `usb-host`), an RP2350 with its builder's firmware. That one's GPIOs
       switch a port's supply or hold its device in reset; the file has its straps, the
       voltages at its ADC, and chips on its I2C (an INA3221, `ina3221.c`, that measures
       the module's supply and its ports'). A device whose supply goes is off the bus
       and forgets what it was told. The LoRa module's code moved here, as it was.
     - **USB's time (`usb_wire.c`):** QEMU's USB devices answer as fast as they are
       asked. These take the time that the specification gives a transfer: 19 packets of
       64 bytes a frame on a full-speed wire (1.2 MB/s), 13 of 512 a microframe at high
       speed (53 MB/s), a full-speed device's packets as split transactions on the
       high-speed bus above the hub, which all share. A HackRF at 20 MSps takes 75 % of
       it, a Proxmark flat out 7 %, a receiver at 25 Hz 0.2 %. Two HackRFs at 20 MSps,
       which would need 150 %, got 26.5 and 26.2 MB/s, the bus 98 and 99 % in use. The
       LoRa module's RP2350 keeps to it too (`fo_usb_dev.c`: 20 us a packet before, 52
       now).
     - **HackRF Pro (`usb_hackrf.c`):** its USB protocol, as firmware 2026.01.3 has it
       (API 1.10): receiving, sending, sweeping. Debian 13's tools (2024.02.1, older
       than the Pro: "Board ID Number: 5 (unknown)") work with it: `hackrf_info`,
       `hackrf_transfer` both ways, `hackrf_sweep`. It hears the Wi-Fi chip's scene
       (`rf_scene.c` now), with a broadcast station and a remote control added for the
       lower bands. The radio has 64 KB of buffer, 1.6 ms at 20 MSps, and an emulated
       computer is often later than that: its clock waits then, or, with `lossy`,
       samples are lost as the firmware counts them. The scene is made on a thread of
       its own, 32 blocks ahead: on QEMU's main thread it took 69 % of a core at 20
       MSps, and every device waited for it.
     - **Proxmark 5 (`usb_proxmark.c`):** a stand-in, its client's frames without its
       firmware. Iceman's `pm3`, built for arm64 from its source of 10 December
       (capabilities 13), takes it for a Proxmark 5: `hw version`, `hw status` with its
       speed test, `hw tune`, `hf search` and `hf mfu` with an NTAG215, `lf search` with
       an EM4100, whose signal the client demodulates itself.
     - **u-blox NEO-M9N (`usb_ublox.c`):** its descriptors as a kernel patch's `lsusb`
       has them, NMEA 4.11 of four systems, and UBX: its version, settings and rates,
       and thirteen of its navigation messages, each decoded with pyubx2's tables to the
       right size and values. Debian's `gpsd` (3.25) takes it for a NEO-M9N, SPG 4.04,
       with a 3D fix where `--gnss` put it and its 32 satellites. In the first version
       gpsd had a fix and an empty sky: it asks for the satellites in UBX, and sets the
       port with the old UBX-CFG-PRT.
     - **How they fare together,** each device with a program of its own: with the
       HackRF at 20 MSps, 39.8 MB/s of 40 from it, 970 kB/s in the Proxmark's speed test
       and the receiver's 25 solutions a second, the bus 81 % in use. That is on a calm
       PC. With the PC at work on other things the emulated CPU is late for the samples:
       17 to 36 MB/s, the HackRF's clock waiting; at 10 MSps still 18 to 20 of 20.
     - **What a real port may have less of,** which nobody has measured: the time a host
       spends asking open serial ports that have nothing; and the RK3576's USB
       controller, whose device tree turns its park mode off at high speed
       (`snps,parkmode-disable-hs-quirk`, in mainline's too). By Synopsys's databook, as
       the kernel's commit d21a797a3eeb quotes it, it then asks for one packet at a
       time.
     - **Who may open them:** FlipCTL's apps are in `dialout` and so have the serial
       ports, but not in `plugdev`, the group that Debian's rule gives the HackRF to; a
       shell's user is in neither.
     - **Found on the way, in the RP2350's model,** by MicroPython, the module's
       firmware in the check (`scripts/fetch_module.py`): it waited for ever for the
       flash's select in IO_QSPI's status, which read 0; and a pin just set up read as
       before, because a write to its pad (its isolation, which the Pico SDK lets go
       last) did not work the pins out again. A module's RP2350 that resets alone lets
       go of its pins to what they switch.
     - **The check:** `linux_check --module` starts `examples/module-hub.json`:
       MicroPython's prompt reads its strap, its ADC and the INA3221, and switches the
       HackRF and the Proxmark on; `scripts/module_usb.py`, which needs nothing
       installed, talks to each, then to all at once; a reset of the RP2350 takes both
       off the bus. A module's kept file follows its device's folder when that is
       renamed.
     - **Removed:** Flipper OS build 2512, which entry 180 kept, and the device made
       from it.
     - **The checks** are entry 184's.
183. **The main loop gives way: a frame on its way to the display had stopped every CPU
     at its devices for up to 70 ms.** Found with entry 182's module: Iceman's `pm3`
     waits 20 ms at most for the rest of a serial frame, and its speed test failed in 9
     of 200 runs, on a calm PC too.
     - **What it was.** The Proxmark's data waited for 15 to 70 ms with no read queued,
       nine times in twenty runs. A note of where each CPU was at those moments: idle,
       or at a device access (the xHCI's doorbell, the GIC's end of interrupt, the
       timer), all of them waiting for the BQL, while the main loop went round and
       round. It had two things to do: the PL330's transfer of a frame to SPI0, and that
       frame's bits through the MCU's PIO (`host_spi.c`). Both cut their work into
       slices so that the CPUs get their turn. But a mutex is not handed over: with work
       left the main loop's poll does not wait, and it has the BQL again before a CPU
       that waited is awake. And `host_spi.c`'s pauses were the DMA's turns.
     - **The main loop (QEMU patch 0034)** owes the others the time that it had the BQL
       now, 0.5 ms at most. Once that is 0.2 ms it gives way for as long, while somebody
       waits. It waits awake: a first version slept, whether or not anybody wanted the
       BQL. That did as well on a calm PC, but on a busy one the thread got its place
       back late: at a load of 49 a USB PD charger's negotiation was reset 32 times in
       ten plug-ins, and 21 times before.
     - **The PL330 (patch 0033)** took each byte through its queues and an address
       translation, twice: 32 cycles for a burst of sixteen, 35 to 42 ms for a frame of
       37 KB. A load or a store goes whole now: 9 to 18 ms.
     - **And an old fault of its:** "dma-pl330 2ab90000.dma-controller: Reset Channel-0
       CS-400f FTC-80000000", on a loaded PC, the transfer lost with it. Since patch
       0012 a channel's turn ended after 256 cycles, inside a burst too. Its bytes at
       the head of the FIFO that all channels share then held up the next one, which the
       deadlock check stopped. Now a turn ends between bursts, and a channel is locked
       up only when none can go on. Tried on the controller alone (the Zynq board's,
       over qtest: random transfers on one to eight channels at once, their request
       lines toggling, and a pause between the DMAC's runs, since qtest's clock stands
       still): before, 240 channels stopped in 200 cases of one or two at once; now none
       in 4,800 cases of up to eight, every byte right.
     - **What it gives,** the old and the new at work at the same moments on one PC: at
       a load of 19 to 30 (medians of five rounds) the worst read of an I2C register
       took 35 ms, not 70, and the worst of 1 ms sleeps was 20 ms late, not 56; on a
       calm PC 9 ms, not 37, and 7, not 19. `pm3`'s speed test: 40 of 40. What is common
       is as it was: the medians and the 99 % of both, reads from the card, the network,
       a process switch, a HackRF's samples, a charger's negotiation on a busy PC.
     - **Not this:** the SD driver's "Interrupt latency" warnings. In one busy stretch
       the old one had 249 of them and the new one 267; they come with the PC's load, as
       earlier entries say.
     - **The checks on a loaded PC** (load 50 to 70, from other work) failed in five
       places where they were too early, not the device wrong. TCPM's first contract
       with a charger was read once, right after the charger's message. `cell_air.py
       --wait` played as soon as the modem logged anything, but a DIAG client turns its
       logs on one equipment ID after another, LTE's last: the first four packets were
       missing, twice the same. The friend that sends the modem's SMS back listened for
       40 and 75 s, which were over before the device had sent one. U-Boot's scan was
       typed and the console left a second later, with the last 15 of its 64 characters
       not read yet, which went with the connection. And a capture read over the console
       had a kernel message in it. Now they wait for what they need, and the capture
       comes with its checksum.
     - **The checks** are entry 184's, which the last of them led to.
184. **A program ran as what its page of memory had held before.** The U-Boot check of
     entry 183, on a loaded PC, ended twice with ModemManager killed by a signal at its
     restart. On the device that happened at every start from some moment on: "*** stack
     smashing detected ***", as glibc's iconv loaded its UTF-16 converter.
     - **What it was.** The converter's file was right in the page cache, by its
       package's checksum. A copy of it worked. And with fresh translations (the
       monitor's `one-insn-per-tb on`) the file itself worked, and failed again with the
       old ones back: QEMU ran TBs made from what the page had held earlier.
     - **Why.** A page with TBs in it is written through a slow path that invalidates
       them. The vCPU that makes the page's first TB clears the page's dirty flag, then
       marks each vCPU's TLB entries for it, under that TLB's lock.
       `tlb_set_page_full()` looked at the flag before it took the lock: if the other
       vCPU did both in between, the new entry went unmarked, and what was written
       through it left the TBs alone. The gap is some instructions long, but on a PC
       with more to do than CPUs the host stops a thread there for milliseconds. This is
       QEMU's own code (11.1.3).
     - **Mended (QEMU patch 0035):** the flag is looked at with the lock held, there and
       before `tlb_set_dirty()`.
     - **Tried** with the gap stretched to 0.3 ms at every fourth fill of the kernel's
       linear map, and a page of code rewritten, read and run by three processes at the
       same moments: before, 8 of 16,000 runs were the page's earlier code; now none of
       37,000.
     - **The checks,** all of them, on the build with entries 182 to 184: PASS.
       `smoke_test` on both boards (52 and 56 s), `linux_check` in full (926 s),
       `--uboot` (642 s), `--module` (178 s), `--lora` (273 s), `--mcu-update` (294 s),
       `--maskrom` (16 s), `sdr_scene_check`, `wifi_air_check`, `bt_air_check`.
185. **MCU firmware dev 37a0fa93: the OTP's final layout and its BOOTSEL LED, FW-01
     fixed, and a fix for FW-08 tried.** Four changes came to Flipper's `dev` after
     0.2.0's source: #368 (the main bus's driver), #362 (`power consumption` frees its
     memory), #348 (the settings' store) and #337 (the OTP).
     - **The OTP (#337):** block 1 has a field more, the display's code, and is 36
       bytes; the firmware takes no other. It writes the USB white label first, then the
       BOOTSEL LED, then the block, and `device_info` has a line for each and for its
       lock. `smoke_test` makes the block for the layout the firmware's `device_info`
       shows, and for the board (F0B1C2's said target 1 until now), so it passes on this
       build and on 0.2.0.
     - **The BOOTSEL LED:** with block 1, F0B1C2's OTP gets a pin for the boot ROM's
       activity light, the Power LED's blue (GPIO35). The emulator could not show it:
       that LED was white in the ROM's USB boot, whatever the OTP had. The model took a
       pin that nothing drives for a low one, and a low pin lights the LED's green and
       blue. They light only while driven low now, as their anodes are on 3.3 V. With a
       blank OTP the LED is red in USB boot, by its gate's pull-up; with block 1 written
       it is red and blue, and the blue goes out while data moves (the firmware sets the
       pin active high: "active low is broken in the bootrom", its docs/OTP.md says).
       `smoke_test` checks it.
     - **The settings (#348):** the store has a new format, so an MCU updated to this
       build starts once with its settings at their defaults, as #348 says; so does one
       taken back to 0.2.0. Between two starts, or two loads of the same build, they
       stay (the link LEDs' brightness, each way, over PICOBOOT). The unit tests ask for
       a value of a wrong size, which logs an error that `smoke_test` knows now.
     - **FW-01 is fixed (#368),** the bus a NACK could lose. It did not come up by
       itself any more, on this build or on 0.2.0, in 461 searches of the bus: the CPU's
       register accesses are slow here, and the NACK comes before the words behind it
       are queued. So gdb gave the driver eight times the clock it divides by
       (`configured_freq`), which slows the bus as much: 0.2.0 lost it in each of 7
       searches, at the first empty address, and this build in none of 191.
     - **FW-08 is not,** but a fix is proposed: #384, by a contributor without a Flipper
       One, who ran the report's steps in this emulator (13 of 32 devices crashed
       without it, none of 32 with it). Built here from its source with Flipper's
       toolchain (a build of `dev` made the same way is Flipper's own, byte for byte):
       with the host writing 0x0300 while blocks 1, 2 and 3 were programmed, 17 of 17
       devices crashed on `dev`, and none of 18 on #384. The flood of writes also keeps
       the CLI from running (a setting is saved above its priority), so blocks 2 and 3
       were written with the next write sent only once the last had arrived.
     - **The charger's check** read the port at the first moment TCPM had it online,
       which on a busy PC could be in the middle of a PD reset: no partner yet, 5 V. It
       waits for the whole contract now. The new firmware has no part in the resets:
       side by side, five plug-ins each, TCPM reset PD as often with 0.2.0 (15 soft
       resets, 11 hard) as with this build (11 and 6), and took a contract each time.
       Once, at a load of 45, the port stayed without its charger after the charger's
       third hard reset in a row (VBUS and the Rp there, the FUSB302's receiver off, "no
       PD" at the charger), for twenty minutes, until it was plugged in anew. Not
       understood, and not seen again.
     - **The checks,** on this build with Flipper OS 2529: PASS. `smoke_test` on both
       boards, and with 0.2.0 too (about 80 s each, four at once). One at a time on a
       calm PC (loads up to 7): `linux_check` in full (98 checks, 832 s), `--uboot`
       (566 s), `--lora` (211 s), `--maskrom` (17 s), `sdr_scene_check` (118 s), the
       Wi-Fi checks (air 174 s, AP 127, WPA2 149, EAP 160, WPA3 192, portal 161, red and
       blue 201) and `bt_air_check` (229 s). `--mcu-update` (1,239 s) and `--module`
       (1,174 s) passed before that, at loads of 31 and 45. The full `linux_check` at a
       load of 30 had 7 of its 98 steps fail: the charger's contract stayed at a fixed
       15 V where FlipCTL moves to PPS (3), the Bluetooth speaker did not pair (3), and
       Linux was still on the 5 GHz network at the WPA3 step. The same steps passed on
       the calm PC.

186. **Flipper OS 2532: the HDMI monitor's speakers, and a session that a busy PC kept
     from starting.** Three nightly builds came after 2529.
     - **What moved:** the kernel, 7.4.0-gafaeb118335e, is 7.4 itself where 2529's was
       its rc6 (since 2530). Of the emulated parts' drivers, file against file (Flipper
       rebases its branch): HDMI's transmitter, its codec and the simple sound card
       (below, since 2531); the VOP2, which lets its IOMMU go before its reset and takes
       the HDMI PHY's clock for every TMDS rate; the CRU's table of PLL rates; the
       DWC3's Rockchip glue, which starts the SuperSpeed link again only from
       SS.Disabled; PCIe, which unmasks its link-down interrupt; and the stmmac, less
       its "down" state. The models took all of it as they were, HDMI's sound aside.
       Flipper's device trees are 2529's, and so is FlipCTL. U-Boot (d799c067, now
       1da2cdec) moved its load addresses, the ramdisk after the kernel's own room.
       OP-TEE and Rockchip's own images changed too, and are not run here.
     - **HDMI's sound:** since 2531 the HDMI sound card has a jack ("HDMI/DP,pcm=0"), by
       Flipper's patches to `hdmi-codec` and `simple-card-utils`; the transmitter takes
       a stream while its output is off; and the card's UCM profile, which had the wrong
       name, is found. So PipeWire has an output for the monitor while it is in, at the
       speaker's priority, and it can be the default. Here it was, and played to no
       one: the emulator's monitor was a DVI one, its EDID without a word on sound, and
       nothing took what SAI6 sent. With `run --hdmi` Flipper OS had no sound then.
     - **The monitor has speakers now:** its EDID has a CTA-861 extension (720p60,
       stereo LPCM at 32, 44.1 and 48 kHz, front left and right, HDMI's own block), and
       SAI6's frames play in QEMU's audio, where `--audio` says, with the codec's. They
       do while the PHY's PLL is on, the link is HDMI's and not DVI's, the transmitter's
       audio datapath is on, and the audio samples and their clock (ACR) are among its
       packets. `fo_voice.c` is the codec's ring and voice, for both. `linux_check`
       plays a tone to the card and one through PipeWire, whose output goes and comes
       with the monitor.
     - **OS-14, a monitor without speakers:** Linux says "plugged in" of the HDMI sound
       card's jack for any monitor, and not only for one that can play. With the EDID of
       one that cannot given to Linux (`edid_override`), HDMI was PipeWire's default
       output after 5 of 5 starts of it, and a tone to it was heard nowhere.
       docs/FIRMWARE_BUGS.md has it. (On 2529 neither the HDMI nor the DisplayPort card
       had a jack: PipeWire had an output for DisplayPort with nothing plugged in, and
       in the one boot looked at it was the default.)
     - **A busy PC's first boot without sound:** at a load of 25 the user's service
       manager (`user@1000`) took longer to start than systemd's 90 s, and systemd ended
       it: a session without PipeWire, so no sound, and no Bluetooth speaker either. The
       launcher's command line gives services 5 minutes now
       (`systemd.default_timeout_start_sec=300`), as it did devices.
     - **The checks on a loaded PC, three more causes:** BlueZ forgets a device 30 s
       after the scan that found it (`TemporaryTimeout`), and the sensor's step alone
       took 45, so the speaker was unknown when it was to be paired (log 185's three
       Bluetooth failures look the same: 31 s there). The check scans again then.
       The Wi-Fi monitor's listener stopped 3 s after the laptop had joined, before it
       had read, seconds behind the air, that the laptop went to sleep: it waits for
       both. And the codec's tone is measured from where the sound file was before it,
       since the monitor plays into the same one. PipeWire's microphone is asked for
       wherever the card has its profile: without a PipeWire that step was left out, and
       nothing said so.
     - **The checks,** on 2532 with the MCU's dev 37a0fa93: `smoke_test` on both boards,
       and with 0.2.0 too (about 80 s each, four at once), PASS. The full `linux_check`
       had 5 of its 100 steps fail on a PC that got busy in its middle, by the three
       causes above. With the checks corrected all 100 passed (1,150 s, loads 9 to 19),
       and so did `--uboot` (1,763 s, loads 10 to 36; still no boot menu, OS-12),
       `--module` (150 s), `--mcu-update` (377 s), `--lora` (360 s), `--maskrom` (16 s),
       `sdr_scene_check` (272 s), `bt_air_check` (349 s) and `wifi_redblue_check`
       (311 s). The other six Wi-Fi checks (air, AP, WPA2, WPA3, EAP, portal) had not
       run yet when this was written.
