#!/usr/bin/env bash
# Open the hub's console (native USB socket). Type: matter esp hub status
# Quit with Ctrl+]
set -euo pipefail
project=$(cd "$(dirname "$0")/.." && pwd)
idf=${IDF_PATH:-$HOME/c6-local-hub/esp-idf}
[[ -n "${IDF_PYTHON_ENV_PATH:-}" ]] || source "$idf/export.sh" >/dev/null 2>&1
port=${1:-}
if [[ -z "$port" ]]; then
    # Native USB = usbmodem<digits only>; usbmodem names with letters are the CH343 UART.
    found=(); for c in /dev/cu.usbmodem*; do [[ -e "$c" && ! "${c#/dev/cu.usbmodem}" =~ [A-Za-z] ]] && found+=("$c"); done
    if [[ ${#found[@]} -ne 1 ]]; then
        echo "Found ${#found[@]} native USB ports: ${found[*]:-none}. Plug into the socket marked USB, or pass the port."
        exit 1
    fi
    port=${found[0]}
fi
cd "$project"
# --no-reset: attaching must not reboot the hub.
exec idf.py -p "$port" monitor --no-reset
