# Making apps

A Flipper One app is FlipCTL's: one Python file with its manifest in its head (`.fap.py`,
drawn with the `flipctl` package that the catalogue's Python Runtime carries), or an
AppImage (`.fap.AppImage`). FlipCTL lists what is in `~/Apps` and runs it on the Flipper's
screen.

In the emulator it is the same FlipCTL on the same Flipper OS, so an app tried here talks
to the same interfaces as on the device: ModemManager for the 5G module (`run --modem`),
NetworkManager and nl80211 for the Wi-Fi (`run --wifi`), FlipCTL's claims for borrowing
hardware.

```sh
./flipperoneemu run --linux --net --modem --detach   # --net: the device fetches over passt
./flipperoneemu app install examples/modem-status.fap.py --open   # into ~/Apps/Dev, then
                                     # FlipCTL opens it (the Python Runtime comes along)
./flipperoneemu key run              # the panel's keys
./flipperoneemu shot app.png         # its screen
./flipperoneemu app install "Wi-Fi Scanner"   # or an app of FlipCTL's catalogue, as its
                                     # App Manager installs it
./flipperoneemu app install NAME --catalogue dist/channel   # or of another catalogue
./flipperoneemu app list
```

A file from this PC goes to the device through passt's gateway (a one-off server on this
PC's loopback); a catalogue app the device downloads itself, checked against the
catalogue's SHA-256. Another catalogue (`--catalogue`) is an `apps.toml` like FlipCTL's
own: a URL ("@gw" for passt's gateway), or a folder on this PC, which the launcher serves to
the device the same way. The runtime a script needs comes from there, or else from FlipCTL's
catalogue.

An app's first start takes a while here (the Python Runtime about half a minute): if
FlipCTL's spinner stays after the app has drawn, a key brings it in front. FlipCTL reads its
folders again when an app is opened, so a changed file is listed anew from its next `open`
(`install --open` does both).

## Examples

| App | What it does |
|---|---|
| [`examples/modem-status.fap.py`](../examples/modem-status.fap.py) | The 5G module's state, through ModemManager |
| [`examples/mesh-chat.fap.py`](../examples/mesh-chat.fap.py) | Meshtastic on the LoRa module: the channel's texts, a message sent, the nodes heard, the radio's region |

```sh
./flipperoneemu run --linux --net --lora --detach
scripts/lora_air.py                  # the air, in a terminal of its own
./flipperoneemu app install examples/mesh-chat.fap.py --open
./flipperoneemu app open Dev/mesh-chat.fap.py  # ... in front, once it has drawn
./flipperoneemu key edit down down ok  # its Region: EU_868 (a new node has none, and is
                                     # silent until it has one; the module restarts)
./flipperoneemu key run ok           # Send: the mesh's bot answers on the channel
```

## Apps on the radios

- **An SDR app** uses BirriaSDR's library on the Wi-Fi chip, which it borrows from FlipCTL:
  [RADIOS.md](RADIOS.md#sdr) has the scene the emulated chip hears, and how to slow its
  clock for an app whose DSP cannot keep up. The emulated chip runs the published
  BirriaSDR (v0.1.0-flipperone.3), not yet the newer builds that the catalogue's SDR
  apps bundle.
- **A LoRa app** opens `ttyACM0`, Meshtastic's serial API (FlipCTL's apps are in its
  `dialout` group; a shell needs sudo): [RADIOS.md](RADIOS.md#lora).
- **An app that watches the cellular network**, as EFF's Rayhunter does for cell-site
  simulators, reads the modem's DIAG port (`ttyUSB0`), which FlipCTL's apps may open too:
  [RADIOS.md](RADIOS.md#the-network-around-it).
