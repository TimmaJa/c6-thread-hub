# C6 Thread Hub: a €10 IKEA KAJPLATS hub on an ESP32-C6

**A DIRIGERA alternative for IKEA KAJPLATS bulbs (and other Matter-over-Thread lights),
running on one small ESP32-C6 board. No IKEA hub, no account, no cloud.**

The board runs its own Thread network, pairs the bulbs over Matter, and serves a small web
app on your home Wi-Fi with rooms, scenes and colours. iPhone widgets work through Shortcuts.

<img src="docs/images/app.png" alt="The phone app" width="300">

Based on [PostmanB/c6-ikea-matter-hub](https://github.com/PostmanB/c6-ikea-matter-hub), which
proved that a single ESP32-C6 can pair IKEA's Matter-over-Thread devices on its own. This
fork adds five lamp slots, Wi-Fi, the phone app, rooms, scenes and saved colours.

## What it does

- Controls up to **5 Matter-over-Thread lights**, such as IKEA KAJPLATS (colour + white).
- Phone web app at `http://lights.local/`: on/off, brightness, white temperature, colour,
  rooms, scenes and saved colours. Add it to your home screen and it feels like an app.
- **iPhone widgets, Control Center buttons and Siri** through Shortcuts
  ([docs/WIDGETS.md](docs/WIDGETS.md)).
- A simple HTTP API, so anything on your Wi-Fi can switch the lights.
- Everything stays in your home.

## What you need

| | What | Notes |
|---|---|---|
| Board | **ESP32-C6 with at least 8 MB flash** and two USB-C sockets | e.g. Waveshare ESP32-C6-DEV-KIT-N16-M, about €10-15 |
| Cable | USB-C **data** cable | Only for installing. Charge-only cables won't work. |
| Power | Any USB phone charger + cable | Runs the hub 24/7 |
| Lights | Matter-over-Thread bulbs | e.g. IKEA KAJPLATS. Keep the pairing codes! |
| Computer | Mac, Linux or Windows | For the one-time install, about 10 GB free |
| Wi-Fi | A 2.4 GHz network | Almost every home router has one |

More on boards, cables and which devices work: [docs/HARDWARE.md](docs/HARDWARE.md).

**Optional: a case.** If you have a 3D printer, a small case that holds the board on its
charger keeps it tidy, like this
[ESP32 socket case on Thingiverse](https://www.thingiverse.com/thing:6072145). That one
was made for a different ESP32 board and charger, so check the size or
[search for an ESP32-C6 case](https://www.thingiverse.com/search?q=esp32-c6+case).

## How to install

- **Let Claude do it (easiest).** Install [Claude Code](https://claude.com/claude-code), open
  this folder in it, plug in the board and paste the prompt from
  [docs/CLAUDE-PROMPT.md](docs/CLAUDE-PROMPT.md). Claude installs the tools, builds, flashes
  and pairs your lamps one by one, and tells you when to plug something in.
- **Do it yourself.** Follow [docs/GUIDE.md](docs/GUIDE.md).

The first time takes about an hour, mostly downloading and building. After that it's 2-3
minutes per lamp.

## What works

- Pairing up to 5 bulbs over Bluetooth, in about 10-30 seconds each
- On/off, brightness, white temperature and colour from the app, widgets and the API
- Rooms, scenes, lamp names and saved colours, stored on the hub
- Wi-Fi and Thread running on the same chip at the same time
- Lamps and the hub reconnect on their own after a power cut

## Should work, not tested yet

- Other ESP32-C6 boards with 8 MB flash or more
- Matter-over-Thread lights from other brands (same standard)
- Installing from Windows or Linux (scripts are there)
- IKEA BILRESA remotes (supported by the upstream code)

Tried one of these? An issue or pull request saying it works (or doesn't) helps others.

## Ideas and room to grow

- **More devices.** Five bulbs and Wi-Fi leave about 100 KB of memory free, and each lamp
  costs roughly 1-1.5 KB. The real limit is the number of Matter connections, so around
  10-15 devices on one board looks realistic after raising the slot count in the code.
- **Other IKEA Matter devices**, such as plugs, should fit the lamp code with small changes.
  Sensors would need new code to read and show their data.
- **Old IKEA TRÅDFRI (Zigbee) devices** aren't supported yet. The C6's radio can speak
  Zigbee or Thread, but not both at the same time, so Zigbee would need a second ESP32-C6
  or H2 as a Zigbee radio next to this hub, plus new code to link the two.
- **A second board as a dedicated Thread radio** would make Wi-Fi and Thread more robust
  under heavy load. See [docs/HARDWARE.md](docs/HARDWARE.md#two-boards).

Espressif doesn't officially recommend running Wi-Fi and Thread on one chip under heavy
load, because they share an antenna. For a handful of lights it works well, but this is a
hobby project, not a product.

## Using it

- **App:** open `http://lights.local/` on your phone (or the IP address the hub shows).
  In Safari: **Share → Add to Home Screen**.
- **Rooms and scenes:** gear icon in the app.
- **Saved colours:** open a lamp with **⋯**, pick a colour, tap **+**.
- **Widgets and Siri:** [docs/WIDGETS.md](docs/WIDGETS.md).

### HTTP API

```
GET  /api/state
GET  /api/set?target=all|lamp:0..4|group:0..5&on=0|1&toggle=1&level=0..100&kelvin=2200..6500&hue=0..359&sat=0..100
GET  /api/scene/apply?id=N
POST /api/scene/save?id=N&name=...         POST /api/scene/delete?id=N
POST /api/group/save?id=N|-1&name=...&members=<bitmask>   POST /api/group/delete?id=N
POST /api/lamp/rename?id=N&name=...
POST /api/color/save?kelvin=N  or  ?hue=N&sat=N           POST /api/color/delete?id=N
```

There is no password: anyone on your Wi-Fi can switch the lights. Don't expose the hub to
the internet.

### Console commands

With the board on your computer's native USB port (`python scripts/hub.py ...` does this for you):

```
matter esp hub status
matter esp hub pair lamp1..lamp5 <11-digit code>
matter esp hub set all|lamp1|group1 on|off|toggle level=50 kelvin=2700 hue=200 sat=80
matter esp hub wifi "NETWORK" "PASSWORD" | wifi on | wifi off | wifi status
matter esp hub channel 11..26     # Thread channel, only before anything is paired
matter esp hub remove <slot>      # unpair a device that is still reachable
matter esp hub forget <slot>      # drop a device that was already factory reset
```

## Trying the app without hardware

`python3 scripts/mock-server.py` runs a fake hub on `http://localhost:8080/` with the real
app, so you can try it or change the design before you have a board.

## License and credits

Apache-2.0, the same as the upstream project. The original work is by
[PostmanB](https://github.com/PostmanB/c6-ikea-matter-hub); see `LICENSE`,
`THIRD_PARTY_NOTICES.md` and `docs/upstream-*.md`.

Changed in this fork: the lamp engine (`main/lamps.cpp`), settings storage
(`main/store.cpp`), Wi-Fi, HTTP API and phone app (`main/web.cpp`, `main/web/`), console
commands (`main/hub.cpp`), build settings, scripts and docs.

Not affiliated with IKEA or Espressif. KAJPLATS, DIRIGERA, TRÅDFRI and BILRESA are IKEA
product names, used here only to describe compatibility.
