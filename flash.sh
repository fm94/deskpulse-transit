#!/bin/bash
# DeskPulse Transit — build + flash for the ESP32-2432S028R (Cheap Yellow Display).
# Usage: ./flash.sh [serial-port]
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
PORT="${1:-/dev/cu.usbserial-110}"
# 115200 upload speed: the CYD's CH340 fails at the default 921600
FQBN="esp32:esp32:esp32:UploadSpeed=115200,PartitionScheme=min_spiffs"

if ! command -v arduino-cli >/dev/null 2>&1; then
  echo "arduino-cli not found. Install it first: https://arduino.github.io/arduino-cli/"
  exit 1
fi

# Keep the toolchain inside the project folder (isolated from your global Arduino setup)
export ARDUINO_DIRECTORIES_DATA="${ARDUINO_DIRECTORIES_DATA:-$DIR/.arduino15}"
export ARDUINO_DIRECTORIES_USER="${ARDUINO_DIRECTORIES_USER:-$DIR/arduino}"
export ARDUINO_DIRECTORIES_DOWNLOADS="${ARDUINO_DIRECTORIES_DOWNLOADS:-$ARDUINO_DIRECTORIES_DATA/staging}"
mkdir -p "$ARDUINO_DIRECTORIES_DATA" "$ARDUINO_DIRECTORIES_USER"

# One-time installs (pinned to the versions this was built and tested with)
if ! arduino-cli core list 2>/dev/null | grep -q "^esp32:esp32"; then
  arduino-cli core update-index
  arduino-cli core install esp32:esp32@3.3.12
fi
if ! arduino-cli lib list 2>/dev/null | grep -q "^TFT_eSPI "; then
  arduino-cli lib install "TFT_eSPI@2.5.43"
fi
if ! arduino-cli lib list 2>/dev/null | grep -q "^ArduinoJson "; then
  arduino-cli lib install "ArduinoJson@7.4.3"
fi

# CYD display configuration (pins, ILI9341_2 driver, fonts)
cp "$DIR/config/User_Setup.h" "$ARDUINO_DIRECTORIES_USER/libraries/TFT_eSPI/User_Setup.h"

# Regenerate pinned root CAs + the embedded web dashboard
python3 "$DIR/tools/gen_certs.py"
python3 "$DIR/tools/gen_webui.py"

arduino-cli compile --fqbn "$FQBN" --warnings none --build-path "$DIR/build" "$DIR/deskpulse"
arduino-cli upload -p "$PORT" --fqbn "$FQBN" --input-dir "$DIR/build" "$DIR/deskpulse"

echo
echo "Flashed. First boot: join the Wi-Fi hotspot 'DeskPulse-Setup' and open http://192.168.4.1"
echo "to pick your Wi-Fi network, then set your stop in the dashboard's Location tab."
