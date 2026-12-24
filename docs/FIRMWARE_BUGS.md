# Firmware bugs found with the emulator

Bugs in the Flipper One's firmware that turned up while FlipperOneEmu was built and
checked: in its MCU firmware (flipperdevices/flipperone-mcu-firmware), numbered `FW-`,
and in Flipper OS (its kernel, flipperdevices/flipper-linux-kernel, and its interface,
FlipCTL, flipperdevices/flipctl, flipctl-slint until 18 December 2026), numbered `OS-`.
They are the firmware's, not the emulator's: each one is read in the firmware's
source, and the entry says what of the emulator, if anything, is in its path.

- **None has been tried on a real Flipper One.** Where the cause is in the source, a
  real one should do the same; where it rests on how the chip behaves, the entry says
  what the datasheet gives and that it was not tried.
- **Reported upstream: FW-08 alone.** Whether to report is Kara's decision; the
  "Reported" column has the issue.
- Each bug has a number that stays its own (`FW-01`, `OS-01`), the firmware builds it
  was seen on, and the entry of `BRINGUP_LOG.md` that has the whole story.

A new bug gets the next number and a row in the table. A bug that is fixed upstream
keeps its row, with the build that fixed it.

## The list

| No. | What happens | Builds | Kind | Reported |
| --- | --- | --- | --- | --- |
| FW-01 | After a NACK on the main board's bus, that bus's state machine runs off its program, and every later transfer on the bus times out until the MCU restarts | dev 87f6cca3 to d3422c98 (0.2.0); fixed upstream (c9eeb398, 2026-12-22), fixed on dev 37a0fa93 | bus lost | no |
| FW-02 | The RPC's screen stream loses a frame drawn while it is still sending the one before; when the screen then stays as it is, the computer's view of it stays stale until the next change | dev 2e3290e4; fixed upstream (d357c3dd, 2026-11-30), fixed on dev 61fa6126 | stale screen over RPC | no |
| FW-03 | An RPC session over the CLI does not end on its close request: the CLI's prompt does not come back until another byte comes, and that byte is lost | dev 2e3290e4 | RPC session left open | no |
| FW-04 | Bytes that reach the USB serial port before its CLI session is up are never read, and the port takes no more input until the MCU restarts | dev 2e3290e4 | USB CLI deaf | no |
| FW-05 | The USB serial port closed while the firmware is still sending leaves every later session there mute (no banner, no answers) until the MCU restarts | dev 2e3290e4 | USB CLI mute | no |
| FW-06 | An RPC session that ends while a message is half received logs "Received empty message (tag=0)": the cut-off message is decoded as a whole, empty one | dev 2e3290e4 | false error in the log | no |
| FW-07 | The CLI's `power consumption` sets up the five INA4230s anew, with full scales of its own, while Flipper OS's driver, which set them up from the device tree's, goes on reading them: two of Linux's channels then read on another scale (`vcc_3v3_control` at two thirds of its current), with nothing logged | dev d3422c98 to 37a0fa93, with Flipper OS 2522 and 2529 | wrong readings in Linux | no |
| FW-08 | `otp program` can crash the MCU partway, what it was writing left unfinished, when another thread writes the flash meanwhile (a setting saved): both use the boot ROM, which counts its steps in one counter a core | 0.2.0 (dev d3422c98), dev 37a0fa93; a fix proposed upstream (#384) | crash, OTP left half written | [#367](https://github.com/flipperdevices/flipperone-mcu-firmware/issues/367) |
| OS-01 | Past a thermal zone's last trip, Linux cannot set the TSADC's alarm ("Failed to set trips: -34") and leaves it armed below the temperature, so it goes off at every sample until the chip is off | Flipper OS 2501 | log errors, alarm left on | no |
| OS-02 | With no computer on the USB gadget, the getty on its serial port (flipserial0) blocks while holding the console's lock, and now and then the debug UART's and tty1's gettys never start: no login | Flipper OS 2501 | no console login | no |
| OS-03 | The image's boot entries for the 6.1.172 kernel (one per profile) cannot boot: their `vmlinuz` is the kernel's configuration, and their device-tree directory has no Flipper One tree. U-Boot lists them in its boot menu, and picking one fails ("Bad Linux ARM64 Image magic!") | Flipper OS 2501 | four of nine boot entries do not boot | no |
| OS-04 | FlipCTL's Settings row "USB-C1 power out" opens nothing: FlipCTL reads Type-C port 0, which on the Flipper One's tree is USB-C2's (the HD3SS3220's), not USB-C1's (the FUSB302's, port 1) | Flipper OS 2501; fixed upstream (flipctl-slint b20a622, 2026-12-09), fixed in 2517 | a setting that does nothing | no |
| OS-05 | The kernel's command line has `console=ttyS4` for the line to the MCU, but the kernel registers four 8250 ports at most (`CONFIG_SERIAL_8250_RUNTIME_UARTS=4`), so there is no ttyS4: UART4 (the tree's `serial4`) is ttyS1, and Linux's console never reaches the MCU | Flipper OS 2501 | the MCU's console line has no console | no |
| OS-06 | FlipCTL's status bar never names a modem's technology (5G, LTE ...): it reads `mmcli --output-keyvalue`'s `modem.generic.access-technologies`, which mmcli prints as an array (`.length`, `.value[1]` ...), so the key is never there and the label stays `--` | Flipper OS 2501; fixed upstream (flipctl-slint 7578a82, 2026-12-02), fixed in 2515 | a status that never shows | no |
| OS-07 | FlipCTL's 5G Modem page never shows the cell (TAC, cell ID, PLMN, PCI, channel, band, RSRP ...): it runs qmicli through qmi-proxy as the desktop's user, and qmi-proxy takes no client but root | Flipper OS 2501; fixed upstream (flipctl-slint 7578a82, 2026-12-02), fixed in 2515 | a page's details always empty | no |
| OS-08 | FlipCTL's 5G Modem page never shows the link's rate (`Link`): it reads `/sys/class/net/IFACE/speed` for the modem's interface, which qmi_wwan, the QMI modem's driver, never has (EINVAL) | Flipper OS 2501; fixed upstream (flipctl-slint 7578a82, 2026-12-02), fixed in 2515 | a row always empty | no |
| OS-09 | A monitor on the HDMI or DP port stays black: the boot entries still map every console to fb1 (`fbcon=map:1`), but the Flipper's own screen no longer has a framebuffer, so HDMI/DP's is fb0 and there is no fb1 | Flipper OS 2505 | no console on HDMI/DP | no |
| OS-10 | A Bluetooth speaker or headphones never connect (`br-connection-profile-unavailable`): WirePlumber registers no A2DP endpoints, because its Bluetooth monitor waits for the user's seat to be active, and since FlipCTL runs outside a login session no session has a seat | Flipper OS 2505 | no Bluetooth audio | no |
| OS-11 | FlipCTL's monitor for the Wi-Fi Scanner hears nothing on most channels: its claim makes NetworkManager's Wi-Fi interface the monitor, and that interface keeps the channel it was last connected on, so mac80211 drops every frame heard on any other | Flipper OS 2505 | an app's monitor deaf | no |
| OS-12 | U-Boot on build 2512's image never boots Flipper OS: it is built without its boot menu, so its boot command's `bootflow menu` fails ("Menu not supported") and the command runs itself again, for ever, until U-Boot's heap runs out ("ERROR : xrealloc failed") | Flipper OS 2512 to 2532 | no boot through U-Boot | no |
| OS-13 | A microphone's volume, once it is changed, counts twice: PipeWire sets it in the codec and applies it again in software, so a recording comes out up to 20 dB louder than it should | Flipper OS 2529 | recordings too loud | no |
| OS-14 | A monitor without speakers can take Flipper OS's sound: the HDMI sound card says "plugged in" for any monitor, so PipeWire has an output for it, which is then the default one | Flipper OS 2532 | no sound with such a monitor | no |

### FW-01: the main bus after a NACK, with words still queued

- **What happens:** a transfer on the main board's bus that gets a NACK where none is
  expected (an address no chip answers) leaves the bus's PIO state machine looping in
  empty instruction memory. From then on every transfer on that bus times out: the
  charger, the gauge, the main expander, the power sensors, the USB-C chips. It lasts
  until the MCU restarts.
- **Why:** the bus is a PIO program (`lib/drivers/i2c_master_pio`, from the Pico
  examples' `pio_i2c`) with autopull at 16 bits. After a NACK the state machine stops
  at `irq wait 0 rel`, and the driver calls `pio_i2c_resume_after_error()`. That
  empties the TX FIFO with forced `out null, 32` instructions until the FIFO is empty
  (`pio_sm_drain_tx_fifo()`). It then forces a jump to the program's wrap target,
  `entry_point`, and clears the flag. Then the driver queues a STOP.
  With autopull, the RP2350 refills the OSR from the FIFO in the same cycle as the OUT
  that empties it (datasheet 11.5.4.2). So the drain ends with the FIFO empty but the
  last word it took still in the OSR. `entry_point` reads that word as a record's
  header (`out x, 6`, `out y, 1`). A START or STOP instruction word (0xFF80, for one)
  gives an instruction count of 63, so the words that come next are executed as
  instructions. The first is the header of the STOP queued after the recovery,
  0x0800, which is `jmp 0`. The program sits at 7 to 24, instruction memory 0 is
  empty, and an empty word is `jmp 0` too: the state machine stays there.
- **When:** at the NACK, words of the transfer are still queued behind the one being
  sent. A probe by `furi_hal_i2c_device_ready()` is the address, one data byte and a
  four-word STOP. On the chip the CPU queues them long before the address byte has
  gone out at 400 kHz, so this should be the usual case. In the emulator the CPU's
  register accesses are slow, and often the NACK comes first, with nothing queued;
  then the recovery works. So here it shows now and then: about one run of the CLI's
  `i2c search main` (106 empty addresses) in ten or twenty.
- **To see it** (in the emulator as it was then): `./flipperoneemu cli 'i2c search main'`
  a number of times; once it has happened, a search finds nothing, and the MCU's log
  fills with errors from the charger, the gauge and the expander.
- **Seen on:** dev 87f6cca3 (2026-11-23), in the emulator, with a trace of the state
  machine's last 64 instructions. Not tried on a real Flipper One. It rests on the
  OSR's refill as the datasheet gives it: a chip that refilled only when an OUT
  needed data would leave the OSR empty, and the recovery would work. The Pico
  examples' own I2C program recovers the same way.
- **A fix, for the firmware:** one more forced `out null, 32` after the drain, which
  empties the OSR with nothing left to refill it from.
- **Fixed upstream:** the firmware's #368 (commit c9eeb398, 2026-12-22) restarts the state
  machine after the drain, which empties the OSR too. Tried here with the main bus at an
  eighth of its speed, so that all of a probe's words are queued before its NACK, as they
  should be on the chip: on 0.2.0 each search lost the bus at its first empty address (7
  of 7), on dev 37a0fa93 none did (191 of 191 found all 11 chips). At its own speed the
  bus was not lost any more in either (247 and 214 searches): in the emulator as it is
  now, the NACK comes first.
- **On a real one,** #368 says, "`i2c search main` finds the same devices". If that is
  with and without the fix, a real chip's search did not lose the bus, and its OSR was
  empty after the drain. Flipper's own emulator of the MCU has a test of this case since
  ("after the first address nobody answers the state machine must take the next probe,
  not time out").
- **Log:** entries 53 and 185.

### FW-02: the RPC's screen stream loses a frame drawn while it sends

- **What happens:** a computer that streams the MCU's screen over the RPC (the CLI's
  `rpc`, a `StartVirtualDisplayRequest`) gets a frame for each change of the screen,
  except one that comes while a frame is still on its way. Then it gets none: when
  the screen then stays as it is, as a menu does once it is drawn, the computer's
  view stays stale until the next change. Here, over the CLI's UART: Settings
  pressed through the RPC on the desktop; the frame of its key shown pressed came,
  and then none for 18 s, while the Settings menu came to the screen.
- **Why:** `rpc_screen_fb_callback()` (applications/services/rpc/rpc_screen_stream.c),
  which the GUI calls with each new frame, takes the stream's mutex with no wait,
  `furi_mutex_acquire(stream->mutex, 0)`, and returns if it cannot: the frame is
  neither copied nor flagged. The stream's thread holds that mutex for the whole of
  `rpc_screen_send_frame()`, the frame's sending. So a frame drawn during a send is
  lost, and the GUI does not draw an unchanging screen again.
- **When:** whenever the screen changes while a frame goes. Over the CLI's UART at
  115200 baud a frame (37 KB) takes about 3.5 s, so it is most changes. Over USB it
  takes milliseconds, so it is the last frame of a quick run of them (an animation's
  end) now and then.
- **What of the emulator is in its path:** the UART carries the frames at its baud
  rate, as on the device. The callback and the thread are the firmware's.
- **Seen on:** MCU firmware dev-25112026-2e3290e4, in the emulator. Not tried on a
  real Flipper One.
- **A fix, for the firmware:** when the copy cannot be made, set a flag that the
  frame was lost (or keep a second buffer), and have the thread, after a send, take
  the GUI's current frame if one was lost (`gui_update()` draws it again). A
  computer can ask for a fresh frame meanwhile: a stop and a start of the stream.
- **Fixed upstream:** the firmware's #311 (commit d357c3dd, 2026-11-30), which also
  run-length encodes the frames: the GUI's callback now only flags a new frame, and
  the stream's thread takes the GUI's current frame itself, after each send, so the
  newest redraw is never lost. On dev-04122026-61fa6126, in the emulator: eight quick
  runs of keys through the RPC in the Settings menu (two to five presses, 30 to
  300 ms apart), each ending with the last frame as the screen is (log 155).
- **Log:** entries 79 and 155.

### FW-03: an RPC session ends on its close request only when another byte comes

- **What happens:** a computer ends its RPC session (the CLI's `rpc`) with an
  `RpcSessionCloseRequest`. The firmware stops the screen stream, but the session
  goes on: the CLI's prompt does not come back. Over the UART it lasts until another
  byte comes, and the session drops that byte, so the first character of the next
  command is lost. Over USB it lasts until the port is closed.
- **Why:** `rpc_cli.c` reads with `pipe_receive(pipe, buffer, 1)`, after
  `pipe_set_state_check_period(pipe, 50)`, under the comment "Wake up every 50 ms to
  check connection and close_request". But `pipe_receive()` (lib/containers/pipe.c)
  loops until all the bytes asked for have come or the pipe is broken: the period is
  only how often it looks at the pipe's state, and it does not return. So
  `session_close_request` (set by `rpc_session_close_handler()` through the session's
  close callback) is looked at only after one more byte. The loop then breaks before
  feeding it to the session, and the byte is dropped.
- **When:** every close request.
- **What of the emulator is in its path:** nothing. The UART and the USB serial port
  carry the bytes as they come.
- **Seen on:** dev-25112026-2e3290e4, in the emulator. Not tried on a real Flipper One.
- **A fix, for the firmware:** a receive that gives up after the period (the pipe's
  stream buffer read with that timeout), so that the loop looks at the flag every
  50 ms as meant. A computer can meanwhile send one byte after the request, half a
  second on: scripts/fo_rpc.py does, and reads to the prompt.
- **A fix proposed upstream:** the firmware's #278 (approved, not merged as of 23
  December) reads the pipe from an event loop of the session's own, with the same
  cause found.
- **Log:** entries 84 and 180.

### FW-04: the USB serial port loses input that comes before its session

- **What happens:** a program opens the MCU's USB serial port and writes at once.
  It gets the CLI's banner, but no answer, then or later: the port takes no more input
  until the MCU restarts. Its output still works.
- **Why:** opening the port raises DTR. TinyUSB's line-state callback signals
  `Connected` to `cli_vcp.c`, and the data's arrival signals `Rx`, both on one event
  flag. `cli_vcp_event_happened()` takes the flags together and handles `Rx` before
  `Connected`. With no session yet (`own_pipe` NULL), `cli_vcp_maybe_receive_data()`
  returns without reading, and the bytes stay in TinyUSB's receive FIFO (64 bytes).
  TinyUSB arms the OUT endpoint again only when a whole 64-byte packet fits in that
  FIFO (`_prep_out_transaction()`), and with one byte in it only 63 do. So the
  endpoint stays unarmed, the computer's next bytes are NAKed, and no `Rx` comes
  again. Nothing else reads the FIFO: the shell's space-freed callback needs data
  in the pipe first.
- **Seen through gdb** (`./flipperoneemu gdb`): the CDC's receive FIFO at write 9,
  read 8, the one byte, and EP2 OUT neither busy nor claimed. In a session that works
  it is busy.
- **When:** the bytes come in one batch with `Connected`, before the CLI's thread has
  handled it. The USB service's thread and the CLI's have the same priority (16), so
  the CLI's runs only once the USB task is through with what it has queued.
- **What of the emulator is in its path:** the computer here (usb_host.c) sends its
  first bulk OUT 20 µs after DTR's control transfer. A PC's program writes only after
  its `open()` returns, so on a real PC the window should be narrower: this would be
  rare there, not usual. Not tried on a real Flipper One.
- **A fix, for the firmware:** once the session's pipe is up in the `Connected`
  handler, read what is waiting (`cli_vcp_maybe_receive_data()`); or handle
  `Connected` before `Rx`. The emulator's tools wait for the banner before they write
  (scripts/fo_rpc.py, the smoke test).
- **Seen on:** dev-25112026-2e3290e4, in the emulator.
- **Log:** entry 84.

### FW-05: the USB serial port closed while output is on its way

- **What happens:** the USB serial port is closed while the firmware is still sending
  (a long `help`, a frame of the RPC's stream, the prompt). Every later session on
  the port is mute: no banner, no answers, until the MCU restarts.
- **Why:** `cli_vcp.c` sets `is_currently_transmitting` when it hands a packet to
  TinyUSB. The next `cli_vcp_maybe_send_data()` that finds the pipe empty clears it,
  after the packet's TxDone. With the port closed the computer stops reading, and the
  packet stays in flight. The `Disconnected` handler frees the pipe and leaves the
  flag. When the port is opened again, the computer reads and the packet completes.
  If its TxDone is handled while there is no session (before `Connected`),
  `cli_vcp_maybe_send_data()` finds no pipe and returns, and the flag stays set. The
  new session's banner then waits in the pipe for a TxDone that never comes, since
  nothing is in flight: `cli_vcp_data_from_shell()` signals a send only when the flag
  is clear.
- **Seen through gdb:** the CliVcp (through the CDC driver's `cb_ctx[0]`) with
  `is_currently_transmitting` true, `is_connected` false and `own_pipe` NULL;
  TinyUSB's transmit FIFO empty and EP2 IN not busy; the CLI's thread waiting in its
  event loop.
- **When:** in the emulator, the computer raises DTR and then reads (usb_host.c), so
  the TxDone and `Connected` race: within a few closes in the middle of `help`. On a
  Linux PC it should be every time. Its cdc-acm submits its reads in its port's
  `activate()`, and `tty_port_open()` raises DTR only after that, in
  `tty_port_block_til_ready()`, so the packet's TxDone comes before `Connected`. Not
  tried on a real Flipper One.
- **A fix, for the firmware:** clear the flag in the `Disconnected` handler, and
  where `cli_vcp_maybe_send_data()` finds no pipe.
- **A fix proposed upstream:** the firmware's #351 (open since 12 December, not
  merged as of 23 December) clears the flag in the `Connected` handler, with the same
  cause: a late TxDone after `Disconnected`, or a transfer that never completes.
  Tested by its author in Flipper's own MCU emulator. When it is in a build, this
  entry gets that build.
- **Seen on:** dev-25112026-2e3290e4, in the emulator.
- **Log:** entries 84 and 179.

### FW-06: a message cut off by the session's end, decoded as an empty one

- **What happens:** an RPC session ends (its close request, or the port closed)
  while the firmware has a message's length and not yet its bytes. The log then has
  `[E][RpcSrv] Received empty message (tag=0)`, though nothing empty was sent.
- **Why:** the session's worker decodes with nanopb from `rpc_pb_stream_read()`
  (applications/services/rpc/rpc.c). When the session ends there, that function sets
  `istream->bytes_left = 0` and returns false. nanopb takes a failed read with no
  bytes left for the message's end: the decode succeeds, with no field. So
  `which_content` is 0 and the worker logs the error (it is ending anyway).
- **When:** a byte goes to the session after its last whole message, and the
  session ends before more come. Here: a byte sent after a close request (FW-03's
  way out) while the request waited behind a stop of the screen stream. The stop
  waits for the frame on its way, seconds over the UART. Caught in the emulator with
  gdb at the log line: the decoder had taken the stop (`02 2a 00`), the close request
  (`02 32 00`) and then that byte (`0d`) as the next message's length.
- **What of the emulator is in its path:** nothing. The bytes came in whole and in
  order.
- **Seen on:** dev-25112026-2e3290e4, in the emulator. Not tried on a real Flipper One.
- **A fix, for the firmware:** on the session's end, leave `bytes_left` as it is (the
  read fails, and so does the decode, whose error the worker already leaves unlogged
  while it ends). Or log the empty message only when the session is not ending.
  scripts/fo_rpc.py reads a stream to its end before it sends a close request.
- **Log:** entry 84.

### FW-07: `power consumption` sets up the power monitors that Linux has set up

- **What happens:** with Flipper OS running, the CLI's `power consumption`
  (`applications/services/power/power_consumption_cli.c`) sets up the five INA4230s
  on the main bus anew: CONFIG1 (all four channels, 1100 µs, 64 samples, continuous),
  CONFIG2, and each channel's CALIBRATION, from its own table of shunts and full-scale
  currents. Flipper OS's `ina4230` driver set the same chips up at its probe, from the
  device tree's table, and goes on reading them with its own scale (its current LSB,
  which the driver keeps) and its cached configuration. Where the two tables differ,
  Linux's hwmon then reads on another scale. On build 2522, in the emulator:
  `vcc_3v3_control` (0x40, input 1: the tree's full scale 4 A, the MCU's 6 A) reads
  27 mA where the rail takes 41, two thirds; `vdd_0v75_s3` (0x40, input 0: 0.3 A and
  the 4× gain range in the tree, 0.5 A and the 1× range in the MCU's table) about
  half; and all five average 64 samples where Linux set 4. Nothing is logged: the
  driver looks at the chip again only when a reading is 0 and the chip's calibration
  reads 0 (a chip that was reset), not for another calibration. It lasts until the
  driver sets the chips up again (its next probe: the next boot).
- **Why:** the main bus has two masters, the MCU and the RK3576's I2C2, and the
  device tree gives the INA4230s to Linux's driver; the CLI's command writes them as
  if they were the MCU's alone. Its table and the tree's agree on the shunts and
  differ on two full scales (VDD_0V75_S3 0.5 A against 0.3 A, VCC3V3_CONTROL 6 A
  against 4 A); the other channels' calibrations come out the same but for rounding.
- **What of the emulator is in its path:** the model (`ina4230.c`) keeps what each
  master writes and measures with it, as the chip does, and the bus lets both through
  as the board does. The currents are the model's; the factors are the two tables'.
- **When:** whenever the command runs on the MCU's CLI while Flipper OS runs: on its
  UART (the USB-C port's USB is the RK3576's then, not the MCU's), as it ran here.
  Not tried on a real Flipper One; both sources say it should do the same there.
- **A fix:** in the firmware, leave the chips' setup alone while the Linux side is
  powered, as it leaves the main expander to the CPU then (read what is there, at
  the calibration the chip holds; or say the command is the host's while it runs),
  and take the device tree's full scales. In the driver, compare its cached
  calibration with the chip's, not only with 0.
- **Seen on:** MCU firmware dev-09122026-d3422c98 with Flipper OS 2522 (its `ina4230`
  driver as build 2517's), in the emulator; and dev-23122026-37a0fa93 with 2529
  (`vcc_3v3_control` 40 mA before the command, 27 after). Its #362 frees the command's
  memory at its end, and leaves the chips as the command set them up.
- **Log:** entries 179 and 185.

### FW-08: a setting saved while the OTP is programmed crashes the MCU

- **What happens:** the CLI's `otp program` prints "Programming OTP..." and the MCU
  crashes: a UsageFault in the boot ROM, at 0x7ff6, in the task `otp`. The log has the
  registers and "System halted"; the CLI is silent until a restart. The OTP is left
  as far as it came, each row for good: in the runs seen on 0.2.0, block 1 was written
  and its page locked, and the USB white label not. The same command again after a
  restart finishes one cut short: on dev 37a0fa93, which writes the white label first
  and block 1 last, it did for 12 of 12.
- **Why:** the boot ROM guards itself with the RP2350's redundancy coprocessor, which
  has one step counter a core. `s_varm_otp_wait_sbpi_done` (its `varm_otp.c`), which
  waits for the OTP's programmer at each command, sets the counter before it waits and
  checks it after; a check that fails faults the core. The firmware calls the ROM's
  `otp_access` from a thread with interrupts on, under a mutex of its own
  (`furi_hal_otp.c`), and its settings store writes the flash from any other thread
  (`furi_hal_nvm_storage.c`: `flash_range_erase`, `flash_range_program`), by ROM
  functions that set the same counter (`connect_internal_flash`,
  `flash_select_xip_read_mode` and others). A switch to such a thread during the
  wait, and the check finds another's count. The mutex keeps two OTP calls apart, not
  an OTP call and a flash write. Any two ROM calls that count their steps can meet so.
- **When:** in the emulator, 7 of 8 runs with the host writing the link LEDs'
  brightness (0x0300, which the firmware saves) over and over while the OTP was
  programmed; none of 9 with it writing an LED's colour, which is not saved, and none
  of 8 with it writing nothing. Without any of that, twice in the smoke test and once
  in its last steps run by themselves, which programmed the OTP as soon as the
  firmware had started (850 ms after, in the one looked at; which thread was in the ROM
  then was not found).
- **What of the emulator is in its path:** the coprocessor's model (`rp2350_coproc.c`),
  whose counter is one a core, as the Pico SDK's `hardware/rcp.h` has it; and the
  length of the wait: the model's OTP is done at once, so the window here is a few
  instructions wide. A real one takes its time over each row, so it should be wider
  there. Not tried on a real Flipper One.
- **On dev 37a0fa93,** whose #337 reworked the OTP and calls the ROM as 0.2.0 does: with
  the host writing 0x0300 while blocks 1, 2 and 3 were programmed, 17 of 17 devices
  crashed, on both boards: 12 in block 1, 3 in block 2, 2 in block 3. 4 of them were at
  0x86, in the ROM's lookup of a function, which the SDK does before each call to it.
- **A fix, for the firmware:** keep the ROM's calls apart: one mutex for the OTP and
  the flash store (and the other ROM calls), or the scheduler suspended around
  `rom_func_otp_access`.
- **A fix proposed upstream:** the firmware's #384 (open since 23 December) suspends the
  scheduler around each OTP call. Built from its source (84ce2fd) and tried in the same
  way, none of 18 devices crashed, and their blocks were valid and locked after a
  restart. Its author had the same from this emulator: 13 of 32 crashed without it,
  none of 32 with it. Other calls to the ROM can still meet a flash write, as it says.
- **Seen on:** MCU firmware 0.2.0 (the same source as dev-09122026-d3422c98) and
  dev-23122026-37a0fa93, on both boards, in the emulator.
- **Reported:** 21 December 2026, flipperdevices/flipperone-mcu-firmware#367.
- **Log:** entries 179 (the hang, not understood then), 180 and 185.

### OS-01: the TSADC's alarm, past the last trip, with a sensor's trim

- **What happens:** when a thermal zone's temperature passes its last trip point, the
  kernel logs two lines and leaves the zone's alarm where it was. On the RK3576 every
  zone's last trip is the critical one, 115 °C. The lines:

  ```
  rk_tsadcv2_temp_to_code: invalid temperature, temp=2147482724 error=511
  thermal thermal_zone1: Failed to set trips: -34
  ```

  The alarm stays armed at the trip just passed, and the temperature is over it, so
  the TSADC raises it again at every sample until the chip is off.
- **Why:** with no trip above, the thermal core calls `set_trips` with `high` as
  INT_MAX. The RK3576's alarm function (`rk_tsadcv3_alarm_temp()`) takes INT_MAX as "no
  alarm" and disables the channel's interrupt. But `rockchip_thermal_set_trips()` adds
  the sensor's trim to `high` first (`high + sensor->trim_temp`). For a sensor whose
  trim is not exactly the base code, the sum is no longer INT_MAX:
  - a trim one code low gives INT_MAX − 923;
  - a trim above overflows, signed, to about −INT_MAX.
  Either goes to `rk_tsadcv2_temp_to_code()`, off its table. That returns an error,
  `set_trips` returns -ERANGE, and nothing is written. Upstream Linux (torvalds/linux
  master, 2026-11-24) has the same lines.
- **When:** a zone above its last trip. On this device that is only past 115 °C, while
  Linux is already shutting down for it ("HARDWARE PROTECTION shutdown"), so what it
  costs is the log lines and the alarm's interrupts in the shutdown's last seconds.
- **To see it:** in the emulator, send the panel link's `ambient 105`, then a busy loop
  on each core. The zones pass 115 °C, and the log has the two lines for every zone
  but one. The TSADC's registers, read from QEMU during the shutdown:
  - HT_INT_EN is 0x37;
  - each armed channel's COMP_INT (its critical code, 381 to 385) is under its DATA
    (382 to 386);
  - INT_PD is pending.
  The zone whose sensor's trim is exactly the base code (channel 3, DDR's trim, as
  the emulator's OTP has it) is disarmed as it should be: the control.
- **Seen on:** Flipper OS build 2501 (kernel 7.4.0-rc4-g08a94c1da821), in the
  emulator, with the trims the emulator's OTP gives: each sensor 0 to 2 codes off.
  - Not tried on a real Flipper One. A real RK3576's trims are its own, and any
    sensor whose trim is not exactly the base code does the same.
  - The repeated alarm follows from the registers; how often it goes off was not
    measured. Here a sample is taken every 100 ms; the chip takes one every 2.5 ms.
- **A fix, for the kernel:** in `rockchip_thermal_set_trips()`, pass INT_MAX on as it
  is: `high == INT_MAX ? INT_MAX : high + sensor->trim_temp`.
- **Log:** entry 58.

### OS-02: the gadget's getty holds the console's lock

- **What happens:** now and then the boot reaches user space but no login ever comes
  on the debug UART (ttyS0), nor on tty1. The kernel runs on, and so do the services:
  the MCU sees CPU state 3, and FlipCTL can draw. But the two gettys never start
  agetty, and nothing answers on the console.
- **Why:** Flipper OS's USB gadget (`usb-ncm-mtp-acm-gadget.service`) has an ACM
  function, whose tty `ttyGS0` is named `flipserial0`. A getty is started on it,
  `serial-getty@flipserial0.service`, beside those for ttyS0 and tty1. Before
  systemd starts agetty for a getty service it sets the service's tty up, and holds
  an exclusive `flock` on /dev/console while it does. The gadget's serial driver
  (`u_serial`) gives a tty no room to write while no host is connected to the gadget
  (`gs_write_room` is 0 until a host configures it). So the flipserial0 getty's setup
  blocks in its first write to ttyGS0, which is a blocking write, and keeps the lock.
  The ttyS0 and tty1 gettys wait for the lock with no timeout. If their setup took
  the lock first, they start, and only the flipserial0 getty hangs, unseen. So the
  order of three processes decides: here 2 boots of 19.
- **When:** any boot with no computer on the USB-C port while the RK3576 has it.
  Until a computer configures the gadget nothing frees the lock. A computer does:
  in a boot that had hung for 340 s, plugging one in (the panel link's `usb 2`)
  brought the console's login 2 s later, as the gadget was configured, and all
  three gettys ran.
- **To see it:** boot Flipper OS in the emulator (`run --linux`) a few times. In a
  boot that hangs, all three gettys' processes are still named `(agetty)` (forked,
  never executed). Their kernel stacks, read from QEMU:
  - two in `__do_sys_flock` → `locks_lock_inode_wait`, holding no tty;
  - one in `ksys_write` → `tty_write` → `n_tty_write` → `wait_woken`, on ttyGS0's
    `tty_struct`.
  Agetty's own strings are nowhere in the guest's memory, as they are in a boot that
  logs in.
- **Seen on:** Flipper OS build 2501 (systemd from Debian 13), in the emulator, since
  the emulator gave USB0 the device role a gadget binds to. Not tried on a real
  Flipper One, where a boot with nothing on the USB-C port should be the same.
- **A fix, for Flipper OS:** start the gadget's getty only once a host has configured
  the gadget, for example from a udev rule on the ACM function's connection rather
  than on the tty's appearance. Or give that service `TTYReset=no` and
  `TTYVHangup=no`, which might be enough, but that is not verified here. The
  emulator's Linux check masks the service on the kernel's command line
  (`systemd.mask=serial-getty@flipserial0.service`, `run --kernel-args`).
- **Log:** entries 63 and 64.

### OS-03: the 6.1.172 kernel's boot entries hold no kernel

- **What happens:** the image's root holds, beside each profile's 7.4.0-rc4 kernel, a
  6.1.172 one with a boot entry of its own (Boot Loader Specification type 1), so
  U-Boot's boot menu has nine entries, four of them 6.1.172. Picking one of those
  fails in U-Boot:
  `Skipping fdtdir /@Minimal/usr/lib/linux-image-6.1.172 for failure retrieving dts`,
  then `Bad Linux ARM64 Image magic!`, `Boot failed (err=-22)`, and U-Boot's shell.
- **Why:** the entry (`/loader/entries/600-flipperos-Minimal-6.1.172+3-0.conf` in the
  `boot` subvolume, and likewise for Desktop, TV Media Box and Router) names
  `linux /@Minimal/usr/lib/modules/6.1.172/vmlinuz`. That file, 218,160 bytes, is not
  a kernel but the kernel's configuration: it begins
  `# Automatically generated file; DO NOT EDIT.` /
  `# Linux/arm64 6.1.172 Kernel Configuration`. It is so in every profile's subvolume
  (Minimal, Desktop and Router read). And the entry's `devicetreedir`,
  `/@Minimal/usr/lib/linux-image-6.1.172`, has 489 device trees of other boards
  (Rockchip's evaluation boards, among them RK3576 ones) and none of the Flipper
  One's, so U-Boot finds no `rockchip/rk3576-flipper-one-rev-f0b0c1.dtb` there. The
  entry's options also name `console=ttyFIQ0`, the console of Rockchip's vendor
  kernels. Its packaging looks to have put the configuration where the image goes.
- **What of the emulator is in its path:** U-Boot reads the files from the microSD
  card's btrfs root through the emulated SD host. The 7.4.0-rc4 entries' files read
  the same way are right: their kernel, a gzip, boots. And the 6.1.172 `vmlinuz` above
  was read straight from the build's image with `btrfs restore` (as
  `scripts/fetch_os.py` reads it), not through the emulator, with the same content.
- **Seen on:** Flipper OS build 2501, in the emulator's boot through U-Boot
  (`run --uboot`), and in the build's image itself. Not tried on a real Flipper One,
  whose U-Boot is the image's own and should fail the same way.
- **A fix, for Flipper OS:** install the 6.1.172 kernel's image as `vmlinuz` (and the
  Flipper One's device trees for it), or leave its boot entries out of the image
  until there is one.
- **Log:** entry 75.


### OS-04: "USB-C1 power out" reads USB-C2's port

- **What happens:** Settings, "USB-C1 power out": Ok opens nothing, and the row
  shows no value. The popup it should open offers charging the Flipper or powering
  what is plugged in with one of the tree's three sets (5 V, 18 W, 27 W).
- **Why:** FlipCTL (`crates/flipper-ui/src/usb_pd.rs`, at the build's revision
  6c8c74e and still on its `dev` branch) reads the port at
  `/sys/class/typec/port0`, and gives up when that port has no
  `select_usb_power_delivery`. On the Flipper One's tree, port 0 is the HD3SS3220's
  (i2c2 0x47, `usb-mux@47`): USB-C2, a host port, with no capability sets. USB-C1,
  the FUSB302's (i2c2 0x22, `typec-portc@22`), with the sets `[pd0] pd1 pd2`, is
  port 1:
  - The typec class numbers ports in the order they register. Both drivers are
    built in (`CONFIG_TYPEC_FUSB302=y`, `CONFIG_TYPEC_HD3SS3220=y`).
  - The FUSB302 comes first in the tree, but its probe needs the charger's VBUS
    regulator (`vbus-supply`, `charger@6b/regulators/vbus`). It defers until the
    BQ25792 has probed, and the BQ25792 comes after both in the tree.
  - The HD3SS3220 needs only two fixed regulators, its interrupt and its pins, so
    it registers first: `hd3ss3220 2-0047: probed revision=0x2`.

  In the emulator, `/sys/class/typec/port0` is `.../2-0047/typec/port0` (power role
  `[source]`) and `port1` is `.../2-0022/typec/port1`
  (`select_usb_power_delivery`: `[pd0] pd1 pd2`).
- **What of the emulator is in its path:** the order comes from the kernel's own
  probing of the board's tree. The emulator's part is that both chips answer on
  the bus. A real HD3SS3220 stays silent for some tens of milliseconds after it is
  powered, which its driver waits out inside its probe; the FUSB302 still waits for
  the charger after it. A real Flipper One should number the ports the same way.
- **Seen on:** Flipper OS build 2501 (FlipCTL 6c8c74e), in the emulator. Not tried on
  a real Flipper One.
- **A fix, for FlipCTL:** look for the port rather than assume its number. For
  example, take the `/sys/class/typec/port*` that has `select_usb_power_delivery`,
  or the one whose device is bound to `fusb302`.
- **Fixed upstream:** FlipCTL finds the port by its connector's label, `USB-C1`
  (flipctl-slint b20a622, "Find the USB-C port by its connector label", 2026-12-09),
  in Flipper OS 2517's FlipCTL (ada2dfaa). On 2517, in the emulator, its charging
  policy, which finds the port the same way, works USB-C1's: a USB PD charger's PPS
  and the port's capability sets (log 178). The Settings row itself was not tried
  again. 2517's kernel also registers the FUSB302's port first (`port0`, USB-C2's
  `port1`).
- **Log:** entry 108.

### OS-05: `console=ttyS4` names no port

- **What happens:** every boot entry's options (and the emulator's direct boot, which
  takes them from the build) have `console=ttyS4,1500000n8`, for UART4, the device
  tree's "MCU interconnect" and its alias `serial4`. No ttyS4 exists: `/proc/consoles`
  lists ttyS0 and tty1 only, so the kernel's messages never go to the MCU, and
  systemd's getty generator, which follows the active consoles, starts no getty there.
  UART4 is ttyS1 (`2ad70000.serial: ttyS1 MMIO32:0x000000002ad70000`).
- **Why:** the kernel has `CONFIG_SERIAL_8250_NR_UARTS=8` but
  `CONFIG_SERIAL_8250_RUNTIME_UARTS=4`, so the 8250 core makes ports 0 to 3 at boot
  (`/sys/module/8250/parameters/nr_uarts` reads 4). A port whose alias names a line
  past those, 4 here, gets the first one free instead: 1, after UART0's 0.
- **What of the emulator is in its path:** none. The numbering comes from the kernel's
  configuration and the device tree's aliases. The emulator's UART4 is a 16550 (the
  DesignWare UART's own registers past it read 0), which 8250_dw registers as it
  would the chip.
- **Seen on:** Flipper OS build 2501, in the emulator. Not tried on a real Flipper One,
  where the same kernel and tree should number it the same.
- **A fix, for Flipper OS:** `CONFIG_SERIAL_8250_RUNTIME_UARTS` of 5 or more (or
  `8250.nr_uarts=12` on the command line), so the alias's line exists; or name the
  console `ttyS1`, which holds only while no UART before it in the tree is enabled.
- **Log:** entry 113.

### OS-06: the status bar's modem technology is always `--`

- **What happens:** with a modem registered (in the emulator, `run --modem`: LTE with an
  NR cell, ModemManager's access technologies `lte, 5gnr`), the status bar shows the
  signal's bars but `--` where the technology should be.
- **Why:** FlipCTL (`crates/flipper-ui/src/status.rs`, `mod modem`, at 6c8c74e) runs
  `mmcli -m N --output-keyvalue` and takes the line whose key is
  `modem.generic.access-technologies`. ModemManager 1.24's mmcli prints that list as an
  array, one line for its length and one for each value:

  ```
  modem.generic.access-technologies.length    : 2
  modem.generic.access-technologies.value[1]  : lte
  modem.generic.access-technologies.value[2]  : 5gnr
  ```

  No line has the key itself, so `label()` gets nothing and returns `--`.
  - Its comment has mmcli name the technologies "newest first", and `label()` shows
    the first it knows. mmcli lists them in the order of ModemManager's flags, oldest
    first. Read as an array, a non-standalone 5G connection (`lte, 5gnr`) would still
    show `LTE`.
- **What of the emulator is in its path:** the modem's registration (QMI's system
  info). The key's form is mmcli's own. The 5G Modem page reads `mmcli -J`, where the
  list is a JSON array, and shows `LTE/5GNR` from it.
- **Seen on:** Flipper OS build 2501 (FlipCTL 6c8c74e, ModemManager 1.24.0), in the
  emulator. Not tried on a real Flipper One, where the same mmcli should print the
  same.
- **A fix, for FlipCTL:** read `.value[1]`, `.value[2]` ... (or `mmcli -J`), and pick the
  newest technology it knows, not the first.
- **Fixed upstream:** FlipCTL's 5G Modem app (flipctl-slint 7578a82, "5G Modem app
  (#3)", 2026-12-02) reads ModemManager over D-Bus, its access technologies as their
  bits. On Flipper OS 2515, in the emulator: the status bar shows `5G` and the bars
  with the modem on LTE and an NR cell (log 175).
- **Log:** entry 121.

### OS-07: the 5G Modem page's cell is always `--`

- **What happens:** Network > 5G Modem shows the operator, the technologies and the
  signal (from ModemManager), but `--` for TAC, Cell ID, PLMN, PCI and the rest below.
- **Why:** FlipCTL (`crates/flipper-ui/src/sysinfo.rs`, `modem()`, at 6c8c74e) gets
  them by running `qmicli -d DEV --device-open-proxy --nas-get-serving-system`,
  `--nas-get-cell-location-info` and `--nas-get-signal-strength`. FlipCTL runs as the
  desktop's user (`user`). qmi-proxy, which ModemManager has the device through, takes
  no client but root: as `user`, qmicli fails ("Cannot read from istream: connection
  broken", "couldn't open the QmiDevice: ... Broken pipe"). The device itself
  (`/dev/cdc-wdm0`, `crw------- root root`) is root's too.
  - As root, the same command prints what the page wants (`3GPP cell ID: '1714947'`,
    `LTE tracking area code: '10783'`, `MCC: '1'`, `MNC: '1'`).
- **What of the emulator is in its path:** the modem's answers to those three QMI
  messages, which root's qmicli shows are there.
- **Seen on:** Flipper OS build 2501 (FlipCTL 6c8c74e, libqmi 1.36.0), in the emulator.
  Not tried on a real Flipper One.
- **A fix, for Flipper OS or FlipCTL:** let FlipCTL's user reach the modem (qmi-proxy
  run for that group, or a udev rule and qmicli without the proxy while ModemManager
  is not using it), or take the cell from ModemManager (`mmcli --location-get`, with
  location's 3GPP source enabled, and `--signal-get`).
- **Fixed upstream:** the same 5G Modem app (flipctl-slint 7578a82) takes the cell
  from ModemManager, not qmicli. On Flipper OS 2515, in the emulator: its Signal page
  has the network (5G NSA), the band and channel, the PCI, the cell ID, the TAC and
  the 4G and 5G signal (log 175).
- **Log:** entry 121.

### OS-08: the 5G Modem page's Link is always `--`

- **What happens:** Network > 5G Modem, connected (an address on its interface, shown
  as `IP`), shows `--` for `Link`.
- **Why:** FlipCTL (`crates/flipper-ui/src/sysinfo.rs`, `modem()` and `link_mbps()`, at
  6c8c74e) takes the bearer's interface from ModemManager (`wwu1u4`) and reads
  `/sys/class/net/wwu1u4/speed` for the downlink's and uplink's rate. That interface
  is qmi_wwan's, and qmi_wwan keeps usbnet's ethtool operations
  (`drivers/net/usb/usbnet.c`, `usbnet_ethtool_ops`), whose link settings come only
  from an MII (`usbnet_get_link_ksettings_mii`: `-EOPNOTSUPP` without one). A QMI
  modem has none, so reading `speed` fails ("Invalid argument") whatever the modem
  does.
- **What of the emulator is in its path:** none: the kernel's driver answers.
- **Seen on:** Flipper OS build 2501 (FlipCTL 6c8c74e, its kernel 7.4.0-rc4), in the
  emulator. Not tried on a real Flipper One.
- **A fix, for FlipCTL:** ask the modem: QMI's WDS Get Current Channel Rate
  (`qmicli --wds-get-channel-rates`, which needs OS-07's fix too) gives the call's
  rates; or leave the row out for a WWAN interface.
- **Fixed upstream:** the same 5G Modem app (flipctl-slint 7578a82) has no `Link`
  row: it shows the data's rates down and up, and the module's USB link on its
  Device page ("USB 3, M.2" on Flipper OS 2515, in the emulator; log 175).
- **Log:** entry 122.

### OS-09: a monitor on HDMI or DP stays black

- **What happens:** with a monitor in the HDMI port from the start (in the emulator,
  `run --hdmi`), Linux reads its EDID and lights it at 1280x720, but the picture stays
  black from boot to login: no kernel messages, no login prompt.
- **Why:** the kernel's Flipper One display driver dropped its fbdev client (kernel
  3688a6740e11, "fixup! drm/tiny: Add driver for the Flipper One display"), so that
  the MCU keeps the last frame across a kexec. Its message says the HDMI/DP outputs
  "then become fb0, so the fbcon map override is no longer needed either". The boot
  entries kept it: every 2505 entry's options still have `fbcon=map:1`. fbcon then
  maps every console to fb1, which no longer exists, and maps none to fb0
  (rockchipdrmfb, the HDMI/DP's), the only framebuffer there is.
  - Mapping the consoles to fb0 by hand (`FBIOPUT_CON2FBMAP`) brings the console to
    the monitor at once, with "Console: switching to colour frame buffer device 160x45"
    and the login prompt.
- **What of the emulator is in its path:** the HDMI output (VOP2, the HDMI's EDID),
  which shows the console once it is mapped there. The kernel's framebuffers and the
  boot entries' options are the build's own.
- **Seen on:** Flipper OS build 2505 (kernel 7.4.0-rc4-g3688a6740e11), in the
  emulator. Build 2501's kernel gave the Flipper's screen fb0 and the monitor fb1, and
  showed the console there. Not tried on a real Flipper One, where the same kernel and
  boot entries should do the same.
- **A fix, for Flipper OS:** drop `fbcon=map:1` from the boot entries' options.
- **Log:** entry 131.

### OS-10: Bluetooth audio never connects

- **What happens:** a Bluetooth speaker (in the emulator, `run --speaker`) is found and
  pairs, and BlueZ finds its A2DP sink by SDP. A connect fails with
  `org.bluez.Error.Failed br-connection-profile-unavailable`, and bluetoothd logs
  "a2dp-sink profile connect failed for ...: Protocol not available". `bluetoothctl
  show` lists no Audio Source or Audio Sink: nothing has registered an A2DP endpoint.
- **Why:** PipeWire's Bluetooth endpoints are registered by WirePlumber's Bluetooth
  monitor. In WirePlumber's `main` profile that monitor runs only while the user's seat
  is active (`monitor.bluez.seat-monitoring`, through logind). FlipCTL 5339d64 ("Run
  outside a login session") dropped the unit's `PAMName=login` session on seat1, and
  the image now lingers the user so that PipeWire runs with nobody logged in. The user
  then has only the manager session that lingering starts, which has no seat: logind
  gives `SEATS=` empty, and WirePlumber logs "Seat state changed: online", never
  "active", so the monitor never starts.
  - A login on the serial console does not change it: its session has no seat either.
  - With `monitor.bluez.seat-monitoring = disabled` in the `main` profile (a drop-in in
    `~/.config/wireplumber/wireplumber.conf.d/`) and WirePlumber restarted, the
    endpoints are there, and the speaker connects, plays and takes its volume.
- **What of the emulator is in its path:** the MT7921's Bluetooth (HCI over USB) and
  the speaker (SDP, AVDTP, SBC, AVRCP), which connect and play once WirePlumber has
  its endpoints. The sessions and WirePlumber's setting are the build's own.
- **Seen on:** Flipper OS build 2505 (FlipCTL 5339d64, WirePlumber 0.5.8), in the
  emulator. On build 2501 (FlipCTL 6c8c74e), FlipCTL's own session on seat1 was
  active, and the same speaker connected and played. Not tried on a real Flipper One.
- **A fix, for Flipper OS:** ship a WirePlumber drop-in that turns seat monitoring off
  for the `main` profile (`wireplumber.profiles = { main = {
  monitor.bluez.seat-monitoring = disabled } }`), as WirePlumber's own
  `main-systemwide` and `main-embedded` profiles do (through their
  `mixin.systemwide-session`).
- **Log:** entry 131.

### OS-11: a monitor made of the Wi-Fi interface hears only its last network's channel

- **What happens:** the Wi-Fi interface is connected to a network on channel 36 (in the
  emulator, `run --wifi`'s FlipperOneEmu-5G), then made a monitor as FlipCTL's
  `wifi-monitor` claim makes it: NetworkManager lets go, then `iw dev W set type
  monitor` with its flags. Tuned to channel 6, it hears nothing: its packet counter
  stays where it is. Tuned back to channel 36, it hears that channel's frames.
  - A monitor interface made anew (`iw phy phy0 interface add mon0 type monitor`)
    hears channel 6.
- **Why:** mac80211 (`net/mac80211/rx.c`, `ieee80211_rx_monitor`) skips a monitor
  interface whose own channel (`vif.bss_conf.chanreq.oper`) is not the frame's. A
  monitor made anew has none, which lets everything pass.
  - One made by changing an interface's type keeps the station's last channel. The
    change of type (`ieee80211_setup_sdata`) clears the interface's type-specific
    state, not its BSS configuration.
  - Tuning the monitor does not change it either: set to channel 6 (`iw dev W set
    channel 6`, which `iw dev W info` then shows), it still filters by channel 36.
  - So the claim's monitor hears only the channel the Flipper was last connected on.
    The Wi-Fi Scanner, watching a network on another channel, gets none of its
    frames. An interface never connected since it was made hears them all.
- **What of the emulator is in its path:** each frame's channel, which the chip's RXD
  gives and from which mt76 makes the frequency the filter compares, as a chip on
  that channel would.
- **Seen on:** Flipper OS build 2505 (kernel 7.4.0-rc4-g3688a6740e11, FlipCTL
  5339d64), in the emulator. Not tried on a real Flipper One, where the same mac80211
  should drop the same frames.
- **A fix, for FlipCTL:** make a monitor interface of its own for the claim (`iw phy
  PHY interface add NAME type monitor flags ...`), as its release already makes the
  managed interface anew. For the kernel: clear the interface's channel when its type
  changes.
- **Log:** entry 132.

### OS-12: U-Boot without its menu, its boot command round and round

- **What happens:** from a card made from build 2512's image, U-Boot
  2027.01-rc3-g2ff22e7d6bf1 (built 2026-12-04) starts, finds the card's ten boot
  entries (BLS, on its btrfs root), says "Menu not supported", and scans again; and
  again, every two seconds or so. No key stops it: Ctrl-C does not, and only `s` at
  its very start, before its autoboot, gets its shell. Within a minute or two its heap
  runs out ("ERROR : xrealloc failed") and its console takes no more input. Flipper OS
  never starts.
- **Why:** its boot command is `bootflow scan -l; if bootflow menu; then cls; bootflow
  boot; else run bootcmd; fi`, as build 2505's was, and `bootflow menu` is there only
  with CONFIG_EXPO (U-Boot's `cmd/bootflow.c`: without it, `printf("Menu not
  supported\n"); return CMD_RET_FAILURE;`). This build's U-Boot is without it. So the
  menu fails at once, and the `else run bootcmd` starts it all again, a level deeper
  each time. Build 2505's U-Boot (2026.10) had the menu, on the Flipper's screen.
- **What of the emulator is in its path:** none of the failure. U-Boot runs from the
  card's u-boot.itb as on the device, the machine in SPL's place. Its scan of the card
  works (the entries are found each time round), and from its shell `bootflow select`
  and `bootflow boot` boot an entry, its kernel, initrd and device tree and all.
- **Seen on:** Flipper OS build 2512 (kernel 7.4.0-rc5-g4d6b7247c3d2), in the
  emulator; and build 2514, whose U-Boot is the same, as is 2513's (log 172); and
  builds 2515 and 2516, whose U-Boot (75340132e0f9, then 0095ca0bfcb5) changed only
  its device tree (logs 175, 176); and build 2517, whose U-Boot (d799c067ba1b) is
  rebased on v2027.01-rc4, its configuration still without the menu (log 177); and
  builds 2522 and 2529, whose U-Boot is 2517's (logs 179, 180); and build 2532, with a
  newer one (1da2cdec6efa, log 186). Not tried on a real Flipper One; a card made from
  the image should loop the same way there.
- **A fix, for the image's U-Boot:** build it with CONFIG_EXPO (and what its menu
  needs), as build 2505's was; or a boot command that does not run itself again when
  the menu fails (`bootflow scan -lb` boots the first entry it finds).
- **In the checks:** `linux_check --uboot` types the boot command without its `else`;
  when the menu is not supported it boots the entry from U-Boot's shell (`bootflow
  select`, `bootflow boot`), and after a reboot it stops U-Boot at its start (`s`) to
  do the same, so the rest of the chain is still checked.
- **Log:** entries 155, 179, 180 and 186.

### OS-13: a microphone's volume applied twice

- **What happens:** since build 2529 PipeWire has the Flipper's two microphones as mono
  sources of their own, with the codec's input gain ("PGA Volume", -12 to +35.25 dB)
  for their volume. Once that volume is changed (`wpctl set-volume`, a slider), a
  recording has it twice: from the codec, and again in software. A 440 Hz tone at the
  internal microphone, against its level at 0 dB:

  | Volume | The gain it stands for | The codec's | From the card (`arecord`) | Through PipeWire (`pw-record`) |
  | --- | --- | --- | --- | --- |
  | 0.25 | -0.87 dB | -1.50 dB | -1.50 dB | -2.38 dB |
  | 0.30 | +3.88 dB | +3.75 dB | +3.75 dB | +7.62 dB |
  | 0.35 | +7.89 dB | +7.50 dB | +7.50 dB | +15.39 dB |
  | 0.60 | +21.94 dB | +21.75 dB | +21.8 dB | +41.8 dB |
  | 1.00 | +35.25 dB | +35.25 dB | +35.2 dB | +55.2 dB |

  - Software's part is 20 dB at most, as much as PipeWire's mixer gives.
  - A new device starts at 100 %, and until its volume is first changed a recording has
    the codec's part alone: +35.25 dB. (Build 2522 left the codec at 0 dB.)
  - It stays so when PipeWire and WirePlumber start again.
- **Why:** the card's new UCM profile (flipperone-linux-build-scripts be93c812,
  `overlays/usr/share/alsa/ucm2/Rockchip/flipper-one/HiFi.conf`) splits its stereo
  capture into two mono devices. Their one channel's position is MONO, and both have
  `CaptureVolume "PGA Volume"`, a control with a left and a right channel.
  - PipeWire's mixer code (1.4.2, `spa/plugins/alsa/acp/alsa-mixer.c`,
    `element_set_volume`) sets such a control for a position it does not have all the
    same, to the loudest volume asked for, and then reports that position's hardware
    volume as 0 dB.
  - `set_volume` (`acp.c`) leaves to software what the hardware did not do: here, all
    of it. PipeWire's main branch still does the same (21 December 2026).
- **Tried:** with left and right positions in the profile in place of MONO (the card's
  channels FL and FR, the internal microphone FL, the headset's FR), recordings at 0.25,
  0.30 and 0.35 are at -0.88, +3.75 and +7.89 dB. With the profile as it was, twice
  again.
- **What of the emulator is in its path:** the codec's gain, in the datasheet's steps
  of 0.75 dB, as `arecord` has it above. The second one is software's.
- **Seen on:** Flipper OS build 2529 (PipeWire 1.4.2, WirePlumber 0.5.8), in the
  emulator. Not tried on a real Flipper One. Build 2522 has no such profile, and its
  microphone's volume counts once. Build 2532 has 2529's profile and the same versions
  of both; it was not measured again there.
- **A fix, for the profile:** no `CaptureVolume`, and the gain set once by the
  profile's own sequence (the volume is then software's alone, and the sources stay
  mono); or left and right positions, as tried, which an application sees as one side
  of a stereo pair. For PipeWire: report the volume it set.
- **In the checks:** `linux_check` records at a gain of 0 dB, where software's part is
  none.
- **Log:** entry 180.

### OS-14: the sound goes to a monitor that has no speakers

- **What happens:** with a monitor in the HDMI port as Flipper OS starts, PipeWire's
  default output is the monitor's, whether it can play sound or not. With one that
  cannot (a DVI one behind an adapter, an HDMI one without speakers) the sound is heard
  nowhere: `pw-play` ends as it should, and the Flipper's speaker stays silent. With the
  monitor pulled out the speaker is the default, and it stays the default when the
  monitor is plugged in again.
- **Why:** since build 2531 the HDMI sound card has a jack ("HDMI/DP,pcm=0": Flipper's
  kernel patches to `hdmi-codec` and `simple-card-utils`), and its UCM profile is found
  by the card's name.
  - The jack says "plugged in" for any monitor. `plugged_cb()` in
    `sound/soc/codecs/hdmi-codec.c` reads what the monitor can play (its ELD) and then
    reports the jack without looking at it. The PCs' driver does look: `update_eld()` in
    `sound/hda/codecs/hdmi/hdmi.c` takes an ELD without a sound format for none.
  - PipeWire then has an output for it, at the speaker's priority: WirePlumber 0.5.8
    gives each card's first device 1000 (`monitors/alsa.lua`), and of two alike its
    `find-best-default-node.lua` takes the first it comes to.
- **To see it:** `./flipperoneemu run --linux --hdmi`, and give Linux a monitor's EDID
  without sound: its first 128 bytes alone, byte 126 zero and the checksum made again,
  into `edid_override` under `/sys/kernel/debug/dri/`. Then the panel's `hdmi 0` and
  `hdmi 1`, and `systemctl --user restart pipewire wireplumber`.
- **What of the emulator is in its path:** the monitor's EDID and its hotplug line. Its
  own monitor has speakers since log 186.
- **Seen on:** Flipper OS build 2532 (kernel 7.4.0-gafaeb118335e), in the emulator: with
  that EDID the ELD has no sound format (`sad_count 0`), the jack is on, the default
  output was HDMI's after 5 of 5 starts of PipeWire, and a tone played to it came out
  nowhere. Not tried on a real Flipper One.
- **A fix, for the kernel:** report the jack only for an ELD that has a sound format
  (`hcp->eld_parsed.sad_count`), as the PCs' driver does.
- **Log:** entry 186.
