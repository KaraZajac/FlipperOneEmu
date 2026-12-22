# Radios

## Wi-Fi

The Flipper One's Wi-Fi and Bluetooth are an MT7921 on USB, which takes its real firmware
from Linux's mt7921u and btusb drivers. NetworkManager has its Wi-Fi (FlipCTL's Wi-Fi menu
too, and the Wi-Fi LED lights once it joins).

With `run --wifi` an access point is near it, on this PC's network (through passt):

| Network | Band | Security |
|---|---|---|
| FlipperOneEmu | 2.4 GHz, 802.11n | Open |
| FlipperOneEmu-WPA2 | 2.4 GHz, 802.11n | WPA2, passphrase `flipperone` (or `--wifi-psk`'s) |
| FlipperOneEmu-5G | 5 GHz, 802.11ax on 80 MHz | Open |
| FlipperOneEmu-WPA3 | 5 GHz, 802.11ax on 80 MHz | WPA3 (SAE, management frames protected), the same passphrase |

FlipCTL's Network > Wi-Fi joins them, or `nmcli dev wifi connect`. Nothing else is ever
found. In monitor mode, as FlipCTL lends the chip to its Wi-Fi Scanner app, it hears the
networks' clients at their work too: a phone, a laptop that joins and leaves, a speaker, a
tablet and a TV, each at its own signal and rate and naming itself in its probes.

## A shared Wi-Fi air

With `run --wifi-air` the chip's radio is a socket, `devices/NAME/wifi-air.sock`, and
`scripts/wifi_air.py` is the medium between devices: a frame one device puts on a channel,
every other device on that channel hears. Several emulated Flipper Ones can share it, red
team against blue.

- The medium has a test network and clients of its own that react: they probe, join,
  send traffic, and come back after a deauthentication.
- Its network can be open, WPA2 (`--beacon-security wpa2`), WPA2-Enterprise (`wpa2-eap`:
  PEAP, EAP-TTLS) or WPA3 (`wpa3`: SAE and PMF; `wpa3-transition`, a downgrade's target).
- An access point run on the chip (hostapd or wpa_supplicant) beacons onto the air and
  takes clients; the medium's clients join it too (`--client-psk`, `--client-wpa3`,
  `--client-eap`).
- On a network the clients speak IP as Android, Windows and Apple devices do: DHCP, DNS,
  their captive-portal checks, and a portal's sign-in form (`--beacon-ip
  internet|portal`; a device's own portal: `scripts/wifi_portal.py`).
- `scripts/wifi_sniff.py` reads the air from a device in monitor mode, and `wifi_air.py
  --selftest` checks the medium itself.

## Bluetooth

BlueZ has the MT7921's Bluetooth. Its scans find an LE beacon and a sensor near it (BlueZ
connects to the sensor: its GATT services, its battery, its heart rate) and a BR/EDR
speaker, which BlueZ pairs with (SSP) and PipeWire plays to (A2DP, SBC; `run --speaker`
keeps what it plays), its volume set over AVRCP.

With `run --bt-air` the chip's LE radio is a socket, `devices/NAME/bt-air.sock`, and
`scripts/bt_air.py` the medium: a scene of advertisers (an iPhone, AirPods, an AirTag,
iBeacon, Eddystone, Fast Pair, Swift Pair, trackers; `--spam` for a BLE spam), and what one
Flipper advertises the others' scans hear. `scripts/bt_sniff.py` tells each kind apart.

## SDR

Lent to an SDR app (FlipCTL's `mt7921` claim), the Wi-Fi chip is BirriaSDR's receiver,
as on the device: its program
booted by the chip's ROM, I/Q at 10 to 80 MSps from 2.19 to 2.61 GHz and 4.5 to 6.2 GHz.
An app uses BirriaSDR's library (libbirriasdr; FlipCTL's FPV Receiver bundles it) and
borrows the chip from FlipCTL (`POST /claim/mt7921` on its socket: the chip without its
drivers, power-cycled, its USB node the app's).

The emulated chip runs the published BirriaSDR, v0.1.0-flipperone.3, which the checks
use (`scripts/fetch_birriasdr.py`, `scripts/sdr_read.py`). FlipCTL's SDR apps in its
catalogue bundle newer BirriaSDR builds since December 2026 (the FPV Receiver, the Radio
Detector): those boot MediaTek's own Wi-Fi firmware and drive the radio through it, which
the model does not do yet, so these apps start and wait for samples
([BRINGUP_LOG.md](BRINGUP_LOG.md), entry 174).

The chip hears a scene: noise, carriers at 2425, 2452.5 and 5500 MHz, the access point's
networks on their channels (`run --wifi`: beacons and traffic), and an analog FPV
transmitter on F4 (5800 MHz, PAL), whose picture the FPV Receiver of November 2026
showed. A HackRF on the GPIO port ([MODULES.md](MODULES.md)) hears the same scene without
the access point, and below the chip's bands a broadcast station at 100.1 MHz (FM, a 1 kHz
tone) and a remote control at 433.92 MHz (on-off keyed, pressed for half a second every
two). The chip's samples never come faster than real time. An app whose DSP the emulated CPU
cannot keep up with, as that FPV Receiver's video, works with the SDR's clock slowed
(`run --sdr-speed 0.05`).

A scene of your own takes the place of the built-in carriers and FPV transmitter (the
access point's networks stay): a text file, one emitter a line, its centre in MHz and its
level at the antenna in dBm. An I/Q recording (a HackRF's, an RTL-SDR's, GNU Radio's) is
replayed at its frequency, over and over:

```sh
cat > scene.txt <<'END'
tone 2430 -50                         # a carrier
wifi 2462 -45                         # an 802.11 transmitter on channel 11
fpv 5740 -50                          # an analog FPV transmitter (F1)
fm 98.5 -45                           # a broadcast station, for a HackRF
ook 868.35 -50                        # a remote control: the 24-bit code 0x123458
iq 2441 -55 drone.cs16 20e6           # a recording at 20 MSps: cs16, cs8, cu8, cf32
END
./flipperoneemu run --linux --net --sdr-scene scene.txt --detach
```

## The 5G modem

With `run --modem` the 5G module's Quectel RM520N-GL is in the M.2 slot, on the board's hub
at USB 3, with the module's five interfaces: DIAG (`ttyUSB0`), NMEA (`ttyUSB1`), two AT
ports and QMI.

- **Its network:** ModemManager registers it on a network of its own (LTE with an NR cell;
  NR alone on 5G standalone cells), and NetworkManager's calls on it reach this PC's
  network (IPv4, through passt); from build 2513 Flipper OS connects them by itself.
  FlipCTL's 5G Modem page shows it.
- **AT:** its AT ports answer Quectel's commands, SMS among them (TS 27.005: `+CMGF`,
  `+CMGL`, `+CMGS` ...; `scripts/modem_at.py` sends them from Flipper OS's shell).
- **GNSS:** its receiver gives a fix where `--gnss LAT,LON[,ALT]` puts it, as NMEA on
  `ttyUSB1`, started as on the device (ModemManager's gps-unmanaged).
- **SMS:** messages reach it over QMI (ModemManager lists them) and AT, and are kept in
  `devices/NAME/modem-sms.json`, as the SIM and the module keep theirs.
- **Airplane mode:** the W_DISABLE1# pin (Linux's rfkill "M.2 WWAN") and Quectel's
  `airplanecontrol`, as on the module.

### The network around it

`scripts/cell_air.py` plays the network and the modem's side of it, and the modem's DIAG
port logs it as the module's firmware does (Qualcomm's diagnostic protocol: RRC and NAS
messages, decrypted NAS among them). EFF's [Rayhunter](https://github.com/EFForg/rayhunter)
reads it as it would a real modem's.

- An attach, a commute, an IMSI asked for as networks ask, and a cell-site simulator's
  tricks: an IMSI catcher, a flood of rejects, a release to 2G or 3G, 2G given priority,
  null ciphering, paging by IMSI.
- On 5G standalone: a registration, a 5G catcher's identity request and reject, a release
  to LTE, null ciphering, a SUCI that hides nothing.
- SMS the phone never shows (a "silent" Type 0, commands for the SIM card), a location
  server asking where the modem is (LPP, answered with its GNSS fix, or by SMS: SUPL INIT),
  and a journey: `far` hears the home cell's identity 390 km from home, `clone` a catcher
  that copies it.

```sh
./flipperoneemu run --linux --net --modem --detach
scripts/cell_air.py --list           # the scenarios, and what Rayhunter 0.13 makes of each
scripts/cell_air.py --wait catcher null-cipher  # (-n NAME) once a client logs
# on the device: sudo python3 modem_diag.py capture --seconds 60 --out cap.qmdl
scripts/cell_air.py --qmdl cap.qmdl catcher  # ... or the QMDL alone, no emulator
rayhunter-check -p cap.qmdl          # (cargo build -p rayhunter-check, in EFF's source)
scripts/cell_air.py --listen 60 --echo  # the modem's own SMS, each sent back
```

`scripts/modem_diag.py` is a DIAG client for Flipper OS's shell: it sets the log masks
(Rayhunter's unless told) and keeps what comes as a QMDL file. ModemManager leaves the
DIAG port alone (its Quectel plugin lists it as ignored), and FlipCTL's apps may open it
(the `dialout` group).

## LoRa

With `run --lora` the LoRa module is on the GPIO header: an RP2350 of its own on the hub's
USB 2.0 port 1, with an SX1262 on its SPI. Flipper has not published the module's
firmware, so it runs Meshtastic's firmware for the Pico 2 (`scripts/fetch_lora.py` fetches
it once, or `--lora FILE.uf2`), and Linux sees a USB serial port, `ttyACM0`, with
Meshtastic's serial API on it.

`scripts/lora_air.py` is the air: it relays between devices' modules, and has a small mesh
of its own, a bot that answers texts (direct messages too: Meshtastic sends those with
PKI, and the bot has keys) and a repeater. `scripts/lora_mesh.py` is a client for Flipper
OS's shell (`info`, `region`, `send`, `listen`), and `examples/mesh-chat.fap.py` an app:
[APPS.md](APPS.md).

```sh
./flipperoneemu run --linux --net --lora --detach
scripts/lora_air.py                  # the air, in a terminal of its own (-n NAME ...)
```
