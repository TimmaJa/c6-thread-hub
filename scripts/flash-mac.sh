#!/usr/bin/env bash
# Flash this firmware from macOS WITHOUT erasing (keeps Thread network, fabric and pairings).
# Mac counterpart of flash-windows.ps1: backs up the whole 8 MB flash to
# private-backups/ (git-ignored, never share it), then writes the images in firmware/.
#
#   scripts/flash-mac.sh            # auto-detect the UART (CH343) port
#   scripts/flash-mac.sh /dev/cu.wchusbserial1234
#   NO_BACKUP=1 scripts/flash-mac.sh   # skip the backup (faster, only for repeat flashes)
#   FIRST_INSTALL=1 scripts/flash-mac.sh  # new board: wipe the factory demo first (asks to confirm)
set -euo pipefail
project=$(cd "$(dirname "$0")/.." && pwd)
idf=${IDF_PATH:-$HOME/c6-local-hub/esp-idf}
# shellcheck disable=SC1091
[[ -n "${IDF_PYTHON_ENV_PATH:-}" ]] || source "$idf/export.sh" >/dev/null 2>&1
fw="$project/firmware"
[[ -f "$fw/flash-manifest.json" ]] || { echo "No firmware/ images. Build first (see docs/ARRIVAL-DAY.md)."; exit 1; }

port=${1:-}
if [[ -z "$port" ]]; then
    # The UART socket shows up as a CH343 bridge; the native USB socket as usbmodem.
    # On recent macOS the CH343 appears as usbmodem<serial with letters>, e.g. usbmodem5A1B2C3D4E5;
    # the native USB port is usbmodem<digits only>.
    found=()
    for c in /dev/cu.wchusbserial* /dev/cu.usbserial* /dev/cu.usbmodem*; do
        [[ -e "$c" ]] || continue
        [[ "$c" == /dev/cu.usbmodem* && ! "${c#/dev/cu.usbmodem}" =~ [A-Za-z] ]] && continue
        found+=("$c")
    done
    if [[ ${#found[@]} -ne 1 ]]; then
        echo "Found ${#found[@]} UART ports: ${found[*]:-none}. Plug the cable into the socket marked UART, or pass the port."
        ls /dev/cu.* | grep -v -E 'Bluetooth|debug-console' || true
        exit 1
    fi
    port=${found[0]}
fi
echo "Flashing via $port"

# Verify images against the manifest and build the esptool argument list.
mapfile_args=$(python3 - "$fw" <<'EOF'
import hashlib, json, sys
from pathlib import Path
fw = Path(sys.argv[1])
m = json.loads((fw / "flash-manifest.json").read_text())
out = []
for e in m["files"]:
    p = fw / e["file"]
    if hashlib.sha256(p.read_bytes()).hexdigest() != e["sha256"]:
        sys.exit(f"Checksum mismatch: {e['file']}")
    out += [e["address"], str(p)]
s = m["flash_settings"]
print(s["flash_mode"], s["flash_freq"], *out)
EOF
)
read -r -a args <<<"$mapfile_args"
mode=${args[0]}; freq=${args[1]}; files=("${args[@]:2}")

if [[ -n "${FIRST_INSTALL:-}" ]]; then
    echo "FIRST INSTALL: this wipes the whole board, including any paired lamps and the Thread network."
    echo "Only do this on a new board (or if you really want to start over)."
    read -r -p "Type ERASE to continue: " answer
    [[ "$answer" == "ERASE" ]] || { echo "Cancelled; nothing written"; exit 1; }
    python -m esptool --chip esp32c6 --port "$port" erase_flash
elif [[ -z "${NO_BACKUP:-}" ]]; then
    backup="$project/private-backups/$(date +%Y%m%d-%H%M%S)"
    mkdir -p "$backup"
    echo "Backing up 8 MB flash to $backup (about 1-3 minutes)"
    python -u "$project/scripts/backup-flash.py" --chip esp32c6 --port "$port" --baud 460800 \
        read_flash --no-progress 0 0x800000 "$backup/flash.bin" || { echo "Backup failed; nothing written"; exit 1; }
fi

python -m esptool --chip esp32c6 --port "$port" --baud 460800 write_flash \
    --flash_mode "$mode" --flash_freq "$freq" --flash_size 8MB "${files[@]}"
echo "Done. Unplug the board and plug it back in (the Mac loses the console after a reset), then:"
echo "  python scripts/hub.py status"
