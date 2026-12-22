# Checks

Each check starts throwaway devices of its own, prints a line for each thing it checks,
and ends with PASS or FAIL. Run them after a change to the machine. All of them, one after
another, take about 50 minutes; longer on a busy PC, where their time limits stretch too:
they count the time the emulator had a CPU, not the clock's.

| Script | What it checks | Time |
|---|---|---|
| `scripts/smoke_test.py` | The MCU firmware alone: it boots, draws, takes keys, answers its CLI, and finds every chip on its buses. `--board f1`, or `--uf2 FILE` for your own build | 1 min |
| `scripts/linux_check.py` | The whole device: Flipper OS beside the MCU, its screen and keys, the charger and battery (a USB PD charger too: TCPM's contract, FlipCTL's PPS and capability sets), sensors, storage, USB, HDMI, Bluetooth and Wi-Fi, the SDR, Ethernet, sound, reboot and power-off. It keeps a booted card in `build/linux-check/` for the modes below | 7 min |
| `scripts/linux_check.py --uboot` | The boot through U-Boot and Rockusb, and the 5G modem: its data, GNSS, DIAG under `cell_air.py`'s scenarios, SMS, airplane mode; a reboot into the MaskROM | 8 min |
| `scripts/linux_check.py --mcu-update` | Flipper OS updating the MCU's firmware, as on the device | 3 min |
| `scripts/linux_check.py --lora` | The LoRa module: its USB, Meshtastic's serial API, a text out and the mesh's answer | 4 min |
| `scripts/linux_check.py --module` | A module of one's own: its USB hub, its RP2350 switching a HackRF's and a Proxmark's supplies, a GNSS receiver, all of them at work at once | 3 min |
| `scripts/linux_check.py --maskrom` | A new device's boot ROM in its USB download: the maskrom protocol, the installer's loader, a usbplug's Loader mode (`--loader FILE`: another) | 15 s |
| `scripts/sdr_scene_check.py` | A scene of one's own for the SDR, found by BirriaSDR's reads where and as loud as the scene puts it | 1 min |
| `scripts/wifi_air_check.py` | The shared Wi-Fi air both ways, its clients, an injected deauthentication | 2 min |
| `scripts/wifi_ap_check.py` | The device as an access point, a client joining through it | 2 min |
| `scripts/wifi_wpa2_check.py` | WPA2-Personal against Linux's own, both ways | 2 min |
| `scripts/wifi_eap_check.py` | WPA2-Enterprise (PEAP, EAP-TTLS) heard from monitor mode | 2 min |
| `scripts/wifi_wpa3_check.py` | WPA3-Personal (SAE, PMF) against Linux's own, and a transition-mode network (a downgrade's target) heard from monitor mode | 2 min |
| `scripts/wifi_portal_check.py` | The air's clients speaking IP to a captive portal on the device | 2 min |
| `scripts/wifi_redblue_check.py` | Two Flipper Ones on one air: red raises a rogue access point and floods deauthentications, blue flags both | 2 min |
| `scripts/bt_air_check.py` | The shared Bluetooth LE air: two Flipper Ones and a scene of advertisers | 3 min |

`linux_check.py` needs a Flipper OS build (`scripts/fetch_os.py`) and BirriaSDR's release
(`scripts/fetch_birriasdr.py`, once); `--lora` needs Meshtastic's firmware
(`scripts/fetch_lora.py`), `--module` MicroPython's (`scripts/fetch_module.py`). It takes
`--board f1` and `--memory 8|16` for the other boards and models, `--keep` to keep the
device afterwards, and `--fresh` for a first boot whatever card is kept.
