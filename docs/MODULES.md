# A module of your own

The Flipper One's GPIO port has a complete USB 2.0 port among its pins, 5 V and 3.3 V, and
pins of both chips: enough for a module with several USB devices behind a hub.
`run --module` puts one there before any hardware exists, and Flipper OS finds its devices
as it would the real ones.

```sh
./flipperoneemu run --linux --net --module hackrf,proxmark,gnss
```

That is a hub with three devices: a HackRF Pro on its port 1, a Proxmark 5 on port 2, a
u-blox GNSS receiver on port 3. `mcu=FILE.uf2` puts an RP2350 there with your own firmware.
On the device:

```sh
lsusb -t                          # the hub at 1-1.1, its devices behind it
sudo apt install hackrf && sudo hackrf_info
sudo python3 module_usb.py all    # scripts/module_usb.py: nothing to install
```

The option is kept in the device's folder (`devices/NAME/module.json`): `--module` alone
starts it with the same module again. The port takes one module, so it is `--module` or
`--lora`.

## The module file

A module with a controller, whose firmware switches the other parts on and off, is
described in a JSON file: `run --module FILE.json`.
[examples/module-hub.json](../examples/module-hub.json) is one; its controller runs
MicroPython (`scripts/fetch_module.py` fetches it once).

```json
{
 "hub": true,
 "draw": 80,
 "ports": [
  {"device": "mcu", "draw": 20},
  "gnss",
  {"device": "hackrf", "power": 2, "reset": 4, "draw": 260},
  {"device": "usb-host", "vendorid": 39620, "productid": 19343}
 ],
 "mcu": {
  "firmware": "controller.uf2",
  "pins": {"5": 1},
  "adc": {"0": 2500},
  "i2c": [{"device": "ina3221", "address": 65,
           "channels": [{"port": 0, "shunt": 20000}, {"port": 3, "shunt": 50000}]}]
 }
}
```

| Key | What it is |
|---|---|
| `ports` | One to four devices, by the hub's ports: a name, or an object with the keys below. `null`: nothing on that port |
| `hub` | A USB2514B between the port and the devices, with a transaction translator each. `false` for a single device with none; there is one unless told when there are more |
| `draw` | What the module itself draws, mA (for a power monitor on it) |
| `mcu` | Its RP2350, wherever it is in `ports` (it need not be) |

A port's object:

| Key | What it is |
|---|---|
| `device` | `hackrf`, `proxmark`, `gnss`, `mcu`, or the name of a USB device of QEMU's. `usb-host` is a real one plugged into this PC, by its IDs in decimal |
| `power` | The RP2350's GPIO that switches its supply, high for on. Without it the device is always on |
| `reset` | The GPIO that holds it in reset while low (the board pulls it up) |
| `start` | How long after that it comes to USB, ms (500) |
| `draw` | What it draws when on, mA |
| anything else | A property of the device: `./build/qemu/qemu-system-aarch64 -device usb-hackrf,help` lists them |

The RP2350's object:

| Key | What it is |
|---|---|
| `firmware` | Its firmware, a `.uf2`; its place is from this file's. It goes into a flash of its own, `devices/NAME/module-flash.bin`, each time this file is given. Without it: MicroPython |
| `package` | `a`, the RP2350A with 30 GPIOs (unless told), or `b`, with 48 |
| `pins` | The levels the board has at its GPIOs, 0 or 1 |
| `adc` | The voltages at its ADC inputs, mV |
| `i2c` | Chips on its I2C: `device` is an I2C device of QEMU's, with its `bus` (0 or 1) and `address` in decimal. `ina3221` is a power monitor: each of its `channels` measures a `port` (0: the whole module) over a `shunt` in µΩ |

What does not fit is said when the device starts, by port and key.

The same devices go into the USB-A port of a running one, from QEMU's monitor
(`socat - UNIX-CONNECT:devices/NAME/monitor.sock`): `device_add
usb-hackrf,bus=usb-bus.1,port=1.2`, `usb-proxmark` or `usb-ublox`.

## The devices

**HackRF Pro** (`hackrf`, 1d50:6089, high speed). What libhackrf talks to: `hackrf_info`,
`hackrf_transfer` and `hackrf_sweep` work unchanged, and what else uses the library should
(SoapySDR and GNU Radio have not been tried).

- It receives the emulator's radio scene ([RADIOS.md](RADIOS.md#sdr)) anywhere from 100 kHz
  to 7.25 GHz: among the rest a broadcast station at 100.1 MHz and a remote control at
  433.92 MHz. `--sdr-scene`, or its `scene`, gives it one of your own.
- What it sends goes to a file, if its `tx` names one (8-bit I and Q).
- Its samples come in real time. When the emulated computer is late for them its clock
  waits; with `lossy` true they are lost, and counted as the firmware counts them.
- Not modelled: firmware updates, the FPGA's other sample formats, triggers.

**Proxmark 5** (`proxmark`, 9ac4:4b8f, full speed). A stand-in: it answers the client's
frames, but none of the Proxmark's firmware runs.

- Iceman's `pm3` takes it for a Proxmark 5: `hw version`, `hw status` with its speed test,
  `hw tune`, `data samples`.
- Two tags are at its antenna: an NTAG215 (`hf search`, `hf 14a info`, `hf mfu info`,
  `hf mfu ndefread`) and an EM4100 (`lf search`, `lf em 410x reader`). `hf-tag` false and
  `lf-tag` `"none"` take them away; `lf-tag` is the EM4100's number.
- The client has to be of the firmware version it plays, whose frames changed often: one
  built from the source of December 2026 (`caps` 13, its capabilities' version).
- The client waits 20 ms at most for the rest of a frame. On a busy PC the emulated
  computer can stand still for longer, and the client then says "too short" or times out:
  ask again.

**u-blox NEO-M9N** (`gnss`, 1546:01a9, full speed). NMEA once a second as it comes from the
maker, and UBX: its version, its settings with rates to 25 Hz, its position, precision, time
and satellites. `gpsd` knows it for what it is. It is where `--gnss LAT,LON[,ALT]` puts it,
with a fix 24 seconds after it gets its supply; its 32 satellites are always the same ones.

**RP2350** (`mcu`). The chip the emulator has for the Flipper's own controller, from its
boot ROM on, so your firmware runs as it is: USB, PIO, DMA, ADC, I2C. It is on the module's
CPU cores in `./flipperoneemu where`. MicroPython's `I2C.scan()` finds nothing: it probes
with the bare pins, which the chips here are not on.

## Who may open them

On Flipper OS (build 2529) an app that FlipCTL starts is in the `dialout` group: it can
open the serial ports, so the Proxmark, the receiver and a controller. The HackRF it cannot:
Debian's rule for it (the `hackrf` package's) gives it to the `plugdev` group. The user of
a shell, on the console or over SSH, is in neither. A module's software needs a udev rule of
its own, or `sudo` meanwhile. ModemManager leaves the Proxmark alone, by its maker's name.

## What fits through its USB

The port's 480 Mbit/s are for everything behind the hub, and the USB-A and USB-C2 ports
share them. At the very most that is 53 MB/s of data. A full-speed device has 12 Mbit/s of
its own below the hub and takes little of the rest. By the USB 2.0 specification's figures:

| Device | What it moves | Of the port's time |
|---|---|---|
| HackRF at 20 MSps, its fastest | 40 MB/s | 75 % |
| ... at 10 MSps | 20 MB/s | 38 % |
| ... at 2 MSps | 4 MB/s | 8 % |
| Proxmark, as fast as full speed goes | 1.2 MB/s | 7 % |
| RP2350's serial port, the same | 1.2 MB/s | 7 % |
| GNSS receiver at 25 Hz | 30 kB/s | 0.2 % |

So one of each fits, all at their fastest at once, in 90 %. The emulated devices keep to
these times: two HackRFs at 20 MSps get half of it each, and QEMU's log
(`devices/NAME/qemu.log`) says after each of a HackRF's streams how full the bus was.

A real Flipper One can have less to give, which only a real one can show:

- **Asking costs time too.** A host keeps asking the serial ports that a program has open
  whether they have something, and each answer "nothing" takes some of the bus. The table
  leaves that out, and so does the emulator. HackRF's makers advise, where 10 to 20 MSps
  give trouble, to have it alone on its bus.
- **The RK3576's USB controller** runs with its "park mode" off for high speed (its device
  tree's `snps,parkmode-disable-hs-quirk`), and then asks for one packet at a time. The
  kernel's own note on the switch says it helps slow devices; what it costs a fast one is
  not published.

## Checked

`scripts/linux_check.py --module` starts the example module and talks to all of it, one
after the other and at once ([TESTING.md](TESTING.md)).
