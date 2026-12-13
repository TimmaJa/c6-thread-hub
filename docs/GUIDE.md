# Step-by-step guide

From an empty board to lamps in a phone app. If you use Claude Code with
[the prompt](CLAUDE-PROMPT.md), Claude follows these same steps and asks you for the physical
parts. Hardware list: [HARDWARE.md](HARDWARE.md).

## 0. Collect this first

**Pairing codes.** Every Matter device has a QR code with an **11-digit number** under it, on
the device and/or the box. Before screwing anything in, number each bulb with a bit of tape and
take a photo of each code with its number. Once a bulb is in a ceiling fitting you can't read
it anymore. Keep the codes private.

**Wi-Fi name and password.** The hub needs **2.4 GHz**. If your router uses one name for
2.4 and 5 GHz, use that name.

**Wi-Fi channel (optional).** Wi-Fi and Thread share the 2.4 GHz band, so it helps to keep
them apart. To find your 2.4 GHz channel (1-13):

- **Mac:** hold **Option**, click the Wi-Fi icon → **Open Wireless Diagnostics** → menu
  **Window → Scan** → **Scan Now**. Look at the row for your network with band 2.4 GHz.
- **Windows:** `netsh wlan show networks mode=bssid`, look for `Band: 2.4 GHz`.
- **Phone:** AirPort Utility's Wi-Fi Scanner (iPhone) or WiFiman (Android).
- **Don't know?** The hub shows it once it's on Wi-Fi (step 7).

| Your Wi-Fi channel | Thread channel |
|---|---|
| 1-3 | 25 |
| 4-8 | 25 (or 11) |
| 9-13 | 15 |

Routers on "auto" move around; Thread 25 works fine next to channels 6 and 11.

## 1. Install and build

The firmware needs **ESP-IDF v5.5.5** and a fixed **ESP-Matter** version. Please don't swap
versions: the patch script checks for exactly these sources.

```bash
scripts/setup-mac.sh      # macOS (needs Homebrew)
scripts/setup-wsl.sh      # Linux, or Windows inside WSL with Ubuntu 24.04
```

This installs everything under `~/c6-local-hub` (about 9 GB) and builds once. Expect 30-60
minutes. Later builds: `scripts/build-mac.sh` or `scripts/build-wsl.sh`. Images end up in
`firmware/`.

## 2. Connect the board

Plug the board **directly** into your computer with a data cable, not through a dock or USB
hub (the native USB port can show up there but pass no data). You should see two ports;
`python scripts/hub.py ports` lists them.

- The **UART** port (USB-serial chip, e.g. CH343) is for flashing.
- The **native USB** port (Espressif) is the hub's console.

On a Mac both are `/dev/cu.usbmodem...`: letters in the name means UART, only digits means
native. Nothing shows up? Try another cable first.

## 3. First install (erases the board)

New boards ship with a demo program in the flash area where the hub stores its pairings, so
the very first install must erase the board. **Don't do this again later**: it deletes all
pairings.

```bash
FIRST_INSTALL=1 scripts/flash-mac.sh                     # macOS, asks you to type ERASE
```

```powershell
.\scripts\flash-windows.ps1 -Port COM5 -FirstInstall     # Windows, your UART port
```

## 4. Check the hub

Unplug the board and plug it back in (after a software reset the computer often loses the
console until you re-plug). Then:

```bash
python scripts/hub.py status
```

Expect five empty lamp slots, `Thread role=4` and around 100 KB of free heap.

## 5. Set the Thread channel

This only works **before** anything is paired:

```bash
python scripts/hub.py channel 25
```

Don't know your Wi-Fi channel? Connect Wi-Fi first (step 7), read the channel from `status`,
set the Thread channel, and pair with `wifi off`, then `wifi on` afterwards.

## 6. Pair the lamps

One at a time:

1. Put the bulb **within a few metres of the hub** and switch it on. A new bulb is in pairing
   mode as soon as it has power.
2. `python scripts/hub.py pair lamp1 12345678901`
3. Wait for `RESULT: paired and live`.
4. Test: `python scripts/hub.py set lamp1 off`, then `set lamp1 on level=30`.

Then lamp2, lamp3 and so on. Not found? Power-cycle the bulb and bring it closer. A bulb that
was paired to something else before needs a factory reset first (for IKEA: switch it off and
on 6 times, ending on).

## 7. Wi-Fi

```bash
python scripts/hub.py wifi "YourNetwork" "YourPassword"
```

The hub restarts (re-plug if the console goes quiet). After about 20 seconds `status` shows
the Wi-Fi channel and the app address. Lamps can take a minute to come back.

## 8. App, rooms and widgets

On your phone, on the same Wi-Fi, open **http://lights.local/** (or the IP address from
`status`). In Safari: **Share → Add to Home Screen**. Use the gear icon to rename lamps and
add rooms and scenes. Widgets and Siri: [WIDGETS.md](WIDGETS.md).

## 9. Move it to a charger

Plug a phone charger into the **UART** socket and put the hub roughly in the middle of your
lamps. After a minute all lamps should be back in the app.

## Updating later

Build, then flash **without** the first-install option:

```bash
scripts/flash-mac.sh
```

It backs up the board to `private-backups/` first (keep that private: it holds your network
keys). Pairings, rooms, scenes and Wi-Fi stay.

## Troubleshooting

| Problem | What to do |
|---|---|
| No ports | Data cable, plugged in directly. |
| Console silent | Unplug and re-plug the board. |
| Lamp not found when pairing | Power-cycle the bulb, bring it closer, factory reset if it was paired before. |
| Lamp "Unreachable" | Off at the wall, or just powered on (give it up to 2 minutes). |
| App doesn't load | Same Wi-Fi? Try the IP address. `python scripts/hub.py wifi status`. |
| Lag or lamps dropping out | Move your router's 2.4 GHz channel away from the Thread channel. |
| Pairing fails only with Wi-Fi on | `wifi off`, pair, `wifi on`. |
| Free heap under ~40 KB | The `CONFIG_ESP_WIFI_*IRAM_OPT` options in `sdkconfig.defaults` must be off. Delete `sdkconfig` and rebuild. |
