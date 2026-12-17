#!/bin/bash
# Print N seconds of raw serial output at 115200.
DIR="$(cd "$(dirname "$0")" && pwd)"
exec python3 "$DIR/cyd_tool.py" peek "${1:-/dev/cu.usbserial-110}" "${2:-4}"
