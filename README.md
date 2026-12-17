# DeskPulse Transit

I got tired of opening the WienMobil app every morning, so I turned a cheap AliExpress display into a live Vienna departure board for my desk.

![DeskPulse Transit on the ESP32 display](docs/device.jpg)

It shows the next departures — line, destination, minutes — from every stop around a location, on a single screen styled after the red-framed Viennese station signs: black board, yellow DIN lettering, red border. Tap the screen to force a refresh.

![Web dashboard](docs/webui.png)

There's a small web dashboard on the device for Wi-Fi, location, brightness and firmware updates.

## Hardware

- **ESP32-2432S028R "Cheap Yellow Display" (CYD)** — the 2.8" 320×240 resistive-touch board with an ESP32-WROOM-32, CH340 USB chip and both micro-USB and USB-C ports. Around €15–25 on AliExpress.
- A USB data cable to flash it.

Nothing else: the screen, touch controller, Wi-Fi and SD slot all come on that board.

## APIs

- **[Wiener Linien OGD realtime](https://www.wienerlinien.at/ogd_realtime)** — U-Bahn, tram and city bus departures (no key). I also read the official stop directory (`wienerlinien-ogd-haltepunkte.csv`) to find the stops around a location and their RBL ids.
- **[ÖBB HAFAS / Scotty](https://fahrplan.oebb.at)** (`mgate.exe`, `LocGeoPos` + `StationBoard`) — S-Bahn, REX and long-distance trains from the nearest ÖBB rail station (no key).

Both sources are merged, deduplicated per line/direction and sorted by time; the next 7 rows are shown. The Wi-Fi side polls Wien every 60 s and ÖBB every 2 min, with backoff when the Wiener Linien API reports its query limit.

## Flash it

1. Install [arduino-cli](https://arduino.github.io/arduino-cli/) (`brew install arduino-cli` on macOS, or download the binary).
2. Clone this repo and run `./flash.sh` — pass your serial port as the first argument if it's not `/dev/cu.usbserial-110` (e.g. `./flash.sh /dev/ttyUSB0`).

The script is self-contained: it installs the ESP32 core and the two libraries (TFT_eSPI, ArduinoJson) into `.arduino15/` and `arduino/` inside the project, copies the CYD display config from `config/User_Setup.h`, regenerates the embedded dashboard and pinned certificates, builds, and uploads at 115200 baud (the CH340 on this board doesn't like 921600).

Already running it? Update over the air from the dashboard's **System** tab, or:

```bash
curl -F "firmware=@build/deskpulse.ino.bin" http://<device-ip>/api/ota
```

## First boot

1. The display broadcasts an open hotspot **DeskPulse-Setup**. Join it from a phone — the captive portal opens automatically, or go to `http://192.168.4.1`.
2. Pick your 2.4 GHz Wi-Fi network, enter the password and save. The screen then shows the device address (`http://deskpulse.local` or its IP).
3. Open that address → **Location** tab → search your stop by name (or enter lat/lon), set the radius, save. That's it.
4. **Display** has brightness, panel colour settings and a colour test. **System** has reboot, factory reset and OTA upload.

It defaults to central Vienna until you set your own stop; settings are stored in NVS and survive updates.

## Notes

- My CYD batch needs colour inversion and BGR order — both are on by default (`invert`, `bgr`). If yours shows a white board or swapped red/blue, flip those in the **Display** tab.
- Fonts in `deskpulse/fonts/` are generated from the macOS DIN Condensed / DIN Alternate system fonts with `tools/mkfont.py`; they're included in the repo, so you don't need a Mac to build.
- Pinout and TFT_eSPI setup follow [witnessmenow/ESP32-Cheap-Yellow-Display](https://github.com/witnessmenow/ESP32-Cheap-Yellow-Display). Libraries: [TFT_eSPI](https://github.com/Bodmer/TFT_eSPI) and [ArduinoJson](https://arduinojson.org/).
- Root CAs are pinned in `certs/` (USERTrust RSA for wienerlinien.at, DigiCert TLS RSA4096 Root G5 for oebb.at).

MIT licensed.
