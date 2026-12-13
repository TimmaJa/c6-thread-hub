# CLAUDE.md – C6 Thread Hub (ESP32-C6 hub for IKEA KAJPLATS and other Matter-over-Thread lights)

You are helping someone set up this firmware on their own computer with their own ESP32-C6
board. They may not be a programmer. Do the technical work yourself, explain briefly in plain
language, and ask them only for physical actions (plug in, power a bulb, read a code) and for
information only they have. Reply in the language the user writes in.

The user-facing docs are the source of truth for the procedure: `docs/GUIDE.md` (steps),
`docs/HARDWARE.md` (boards, limits), `docs/WIDGETS.md` (Shortcuts). Follow the guide's order.

## What this is

- One ESP32-C6 runs a Thread network and a Matter controller (no border router, no cloud).
- Up to 5 Matter-over-Thread lamps (`lamp1`..`lamp5`) and 2 BILRESA remotes (`remote1`, `remote2`).
- Wi-Fi station + HTTP server on the same chip serving the phone app (`main/web/index.html`) at
  `http://lights.local/`, with rooms, scenes, colours and saved colours.
- Console on the native USB port (`matter esp hub ...`); `scripts/hub.py` wraps it.
- Fork of PostmanB/c6-ikea-matter-hub (Apache-2.0). Keep the attribution.

## Status

Tested on hardware: Waveshare ESP32-C6-DEV-KIT-N16-M, five IKEA KAJPLATS bulbs,
macOS, Wi-Fi and Thread on one chip. Free heap with Wi-Fi + 5 lamps about 100-110 KB.
Not tested: Windows/Linux installs, other boards, other brands, BILRESA, more than 5 devices,
the two-board RCP setup, `setup/index.html`.

## Pinned build (do not substitute versions)

- ESP-IDF **v5.5.5**; ESP-Matter `release/v1.5` at `ae9001236dddd3f5fd953bed1c4f483c1b9beba3`
  (connectedhomeip `392b307067a10514615ea4fbd3edae5da5b25133`).
- `scripts/patch-sdk.py <esp-matter dir>` patches the SDK (idempotent, fails closed).
- macOS: `scripts/setup-mac.sh` once, then `scripts/build-mac.sh`. Linux/WSL: `scripts/setup-wsl.sh`,
  then `scripts/build-wsl.sh`. Toolchain lives in `~/c6-local-hub`. First build takes 15-30+ minutes:
  run it in the background and keep the user informed.
- Builds export flash images to `firmware/` (git-ignored).
- 8 MB flash layout on purpose (`partitions.csv`); boards need >= 8 MB. Don't change it.

## Hardware facts learned the hard way

- The board must be plugged **directly** into the computer. Behind a dock/USB hub the native
  USB port enumerated but passed no data (not even esptool or OpenOCD).
- After any software reset (flashing, `wifi ...`, restart), macOS often loses the native USB
  console until the board is **unplugged and re-plugged**. Ask the user to re-plug; don't
  debug the firmware for this.
- On the Waveshare board one cable shows both ports. macOS: CH343 UART = `usbmodem` + letters,
  native USB = `usbmodem` + digits. Generally: Espressif VID 0x303A = native (console),
  0x1A86/0x10C4 = UART bridge (flashing). `python scripts/hub.py ports` shows them.
- **Flash through the UART port.** Console through the native port. Charger into the UART socket.
- A new board's factory demo overlaps `matter_nvs`: the **first** install needs a full erase
  (`FIRST_INSTALL=1 scripts/flash-mac.sh`, or `flash-windows.ps1 -FirstInstall`). Ask first.
- Wi-Fi driver code is kept in flash (`CONFIG_ESP_WIFI_*IRAM_OPT=n`); without that, heap fell to
  38 KB with Wi-Fi + 5 lamps.

## Procedure (details in docs/GUIDE.md)

1. Check OS, disk space (~10 GB), install toolchain, build. Meanwhile collect from the user:
   number of lamps, which lamp goes where and which rooms, Wi-Fi name, Wi-Fi channel if known.
   Pairing codes and the Wi-Fi password only when needed.
2. Board plugged in directly; identify ports; first install with erase (ask), re-plug.
3. `python scripts/hub.py status`: expect Thread role=4 and ~100 KB heap.
4. Thread channel before any pairing (`channel N`, table in the guide). If the Wi-Fi channel is
   unknown, connect Wi-Fi first, read it from `status`, set the channel, then `wifi off` for pairing.
5. Pair one lamp at a time: user powers the bulb near the hub, `python scripts/hub.py pair lampN CODE`,
   wait for `RESULT: paired and live`, test off/on, ask the user to confirm it switched.
6. Wi-Fi (`wifi "SSID" "PASSWORD"`, restarts), read the app URL and heap from `status`.
7. Names and rooms through the API (`/api/lamp/rename`, `/api/group/save`) or the app.
8. Offer widget URLs from `docs/WIDGETS.md` for their rooms and scenes.
9. Hub to charger (UART socket), check via `http://lights.local/api/state` that all lamps return.

## Rules

- Keep the pinned SDK versions and `scripts/patch-sdk.py`. Keep Apache-2.0 attribution.
- **Secrets:** pairing codes, the Wi-Fi password, `private-backups/` and NVS dumps never go into
  git, commits, issues or anything online. If the user wants them saved, use `setup-private.md`
  (git-ignored). When showing commands that contain the password, mask it in your messages.
- Never erase flash or NVS without the user's explicit OK. Later updates use `scripts/flash-mac.sh`
  without `FIRST_INSTALL` (it backs up first).
- The Thread channel can only change before anything is paired.
- Lamp commands stay idempotent absolute targets (no Toggle cluster command, no unbounded Move);
  the app's toggle is resolved to On/Off on the hub.
- All Matter calls happen on the CHIP thread; other tasks (httpd) only change plain data under
  `esp_matter::lock::ScopedChipStackLock` and call `hub_kick()`.

## If Wi-Fi + Thread on one chip misbehaves

Symptoms: pairing fails only with Wi-Fi on, commands time out, subscriptions drop, sliders lag.
1. Compare Thread and Wi-Fi channels (`status`). Suggest fixing the router's 2.4 GHz channel.
2. Pair with Wi-Fi off (`wifi off`, restarts), then `wifi on`.
3. Two-chip fallback: second C6/H2 flashed with ESP-IDF `examples/openthread/ot_rcp`, connected
   over UART (TX/RX/GND/3V3); hub switched to `RADIO_MODE_UART_RCP` in `app_main` and matching
   Kconfig. Larger change; plan it with the user first.

## Map of the code

- `main/hub.cpp` – slots, pairing/remove/map console, remote events, Thread start, fabric IPK,
  migration of upstream pairings, 200 ms control tick, starts Wi-Fi.
- `main/lamps.cpp` – per-lamp state subscription and latest-wins command engine.
- `main/store.cpp` – NVS config: lamp names, 6 rooms, 6 scenes, remote→room, Wi-Fi, saved colours.
- `main/web.cpp` – Wi-Fi station, coexistence, mDNS `lights.local`, HTTP routes and JSON.
- `main/web/index.html` – the phone app. `scripts/mock-server.py` serves it with a fake hub.
- `scripts/hub.py` – console client (status, pair with log follow, any hub command).
- `credentials.cpp`, `paa_cert/`, `partitions.csv` – unchanged from upstream.

HTTP API: see README.md. No authentication by design (home network only).
