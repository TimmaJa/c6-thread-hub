#!/usr/bin/env bash
# Build the firmware on macOS/Linux and export the flash images to firmware/.
# First build: 15-30 minutes. Later builds: a few minutes.
set -eo pipefail
project=$(cd "$(dirname "$0")/.." && pwd)
R=${C6_HUB_BUILD_ROOT:-$HOME/c6-local-hub}
source "$R/esp-idf/export.sh" >/dev/null
source "$R/esp-matter/export.sh" >/dev/null
cd "$project"
python scripts/patch-sdk.py "$R/esp-matter"
[[ -f sdkconfig ]] || idf.py set-target esp32c6
idf.py build
python scripts/export-build.py build firmware
echo "Firmware ready in firmware/. Flash with scripts/flash-mac.sh"
