# Hardware: what to buy, what works, how far it goes

## The board

You need an **ESP32-C6** with **at least 8 MB of flash**. The C6 is the chip that matters:
it has Wi-Fi (for the phone app), Bluetooth (for pairing) and an 802.15.4 radio (for Thread)
on one chip.

**Tested:** Waveshare **ESP32-C6-DEV-KIT-N16-M** (16 MB flash, about €10-15).
It has two USB-C sockets, which you want:

- **UART**: goes through a small USB-serial chip. Used for flashing, and for the charger later.
- **USB**: the chip's own (native) USB. The hub's console lives here.

On this board one cable in either socket shows both ports, because there is a tiny USB hub
on the board.

**Other boards that should work** (not tested yet):

- Espressif **ESP32-C6-DevKitC-1-N8** (8 MB) or a DevKitC-1 with more flash. Same layout of
  two USB sockets.
- Any other C6 board with **8 MB or more** flash and both a USB-serial chip and native USB.

**What won't work out of the box:**

| Board | Why not |
|---|---|
| ESP32-C6 with 4 MB flash (e.g. Seeed XIAO ESP32C6, many "mini" boards) | The firmware is about 2.3 MB and the partition layout needs 8 MB. |
| ESP32-H2 | No Wi-Fi, so no phone app. Fine as a second radio board, see below. |
| ESP32, ESP32-S3, ESP32-C3 | No 802.15.4 radio, so no Thread. |
| ESP32-C5 | Has Wi-Fi and Thread, but nobody has tried this firmware on it. |

Buying two boards is not a bad idea: the second one is a spare, and it's what you'd need
for the two-board setup further down.

## Cables and power

- **USB-C data cable** for installing. Test: if your phone shows up on your computer with it,
  it's a data cable. Charge-only cables are the most common reason nothing shows up.
- **USB charger** for running the hub, any phone charger (5 V, 1 A or more is plenty) and a
  cable that fits. Plug it into the **UART** socket. PostmanB found that the native socket
  sometimes doesn't start properly from a charger.
- Put the hub roughly in the middle of your lamps. Bulbs relay messages for each other, so it
  doesn't need to be close to every one.

## Which IKEA devices work

IKEA sells two generations of smart home stuff, and they use different radios:

| | Matter over Thread (new) | Zigbee (old TRÅDFRI) |
|---|---|---|
| Examples | KAJPLATS bulbs, BILRESA remote, and the rest of IKEA's newer Matter range | TRÅDFRI bulbs, control outlet E1603, TRETAKT plug, STYRBAR remote |
| How to recognise | Box shows the **Matter** logo and **Thread**; device has a Matter QR code with an **11-digit number** | Box says Zigbee or "requires TRÅDFRI gateway / DIRIGERA"; no Matter code |
| Works with this hub | **Yes** (bulbs tested, BILRESA by upstream) | **Not yet** (needs a second board, see below) |

Matter-over-Thread lights from **other brands** use the same standard and should work too,
but haven't been tested yet. Matter-over-**Wi-Fi** devices won't: this hub only speaks Matter
over Thread.

Zigbee would need a separate Zigbee radio. The C6 can technically speak Zigbee, but not at the
same time as running your Thread network. See "two boards" below.

## How many devices fit

The firmware has **5 lamp slots and 2 remote slots**. That's a choice in the code, not a hard
limit of the chip. If you raise it, these are the real limits:

- **Connections:** the Matter stack keeps at most about 17 secure sessions open, and every
  device holds one permanently. Pairing needs a spare one.
- **Memory:** each lamp costs roughly 1-1.5 KB. With Wi-Fi on and 5 lamps the hub has about
  100-110 KB free, and pairing or Wi-Fi reconnects need temporary room on top.
- **Thread** itself is not the bottleneck. Mains-powered devices (bulbs, plugs) act as routers
  and a Thread network can have up to 32 of them. Battery devices (remotes, sensors) attach to a
  router, and your bulbs can host them too.

Estimate: **10-15 devices** on one C6 is realistic after raising the slot count. More than
that would mean bigger session pools (costs memory) or the two-board setup.

What raising it involves: more slots in `main/slots.h`, wider room bitmasks, and carefully
converting the saved settings so existing names, rooms and scenes survive the update. Plugs
(on/off only) fit the lamp code almost as they are. Sensors would need new code to read their
data and show it in the app.

## Two boards

The firmware currently runs everything on one board. A second board opens up a few options.
None of these are built or tested yet; they're ideas with a known path.

1. **Dedicated Thread radio (Espressif's recommended layout).** The second C6 (or an H2) runs
   Espressif's `ot_rcp` example and only does the Thread radio. The hub talks to it over 4
   jumper wires (TX, RX, GND, 3V3). Wi-Fi and Thread then no longer share one antenna, which
   makes everything more robust, especially with lots of Wi-Fi traffic. Needs a small change in
   `app_main` (`RADIO_MODE_UART_RCP`) and the matching settings.
2. **Zigbee for old TRÅDFRI devices.** The second board as a Zigbee coordinator with
   Espressif's Zigbee SDK, talking to the hub. That's a real project: Zigbee pairing, a link
   between the boards, and a new device type in the app.
3. **Two separate hubs.** Simplest way to go beyond the device limit today: two hubs, each with
   its own Thread network and its own lamps. No code changes, but two apps, and both call
   themselves `lights.local`, so open the second one by its IP address (or change
   `HUB_HOSTNAME` in `main/web.h` before building it).
