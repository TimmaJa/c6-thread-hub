# Widgets, Siri and buttons

The hub has a simple web API, so any app that can open a URL can switch your lights. On an
iPhone that's the built-in Shortcuts app, which gives you home screen widgets, Control Center
buttons and Siri for free. These only work while your phone is on your home Wi-Fi.

Use `lights.local` in the URLs rather than the IP address: the name keeps working if your router
hands the hub a different address.

## Useful URLs

Lamps are numbered from 0 here (lamp1 = `lamp:0`), rooms in the order you created them
(first room = `group:0`), scenes too (Cosy = `id=0`, Bright = `id=1`).

| Button | URL |
|---|---|
| Room 1 on/off | `http://lights.local/api/set?target=group:0&toggle=1` |
| Lamp 4 on/off | `http://lights.local/api/set?target=lamp:3&toggle=1` |
| Everything off | `http://lights.local/api/set?target=all&on=0` |
| Everything on, warm, 40% | `http://lights.local/api/set?target=all&level=40&kelvin=2700` |
| Lamp 1 purple | `http://lights.local/api/set?target=lamp:0&hue=280&sat=90` |
| Scene "Cosy" | `http://lights.local/api/scene/apply?id=0` |

Not sure about a number? Open `http://lights.local/api/state` in a browser: it lists every
lamp, room and scene with its `id`.

## iPhone: make a shortcut

1. Open **Shortcuts** and tap **+** (top right).
2. Tap **Add Action**, search for **URL** and choose
   **Get Contents of URL**.
3. Tap the blue **URL** field and paste one of the URLs above.
4. Tap the name at the top → **Rename**, e.g. "Living room". The same menu has
   **Choose Icon** for an icon and colour.
5. Tap **Done**.
6. Tap the new shortcut once to test it. The first time, iPhone asks whether Shortcuts may use
   the local network or connect to lights.local: choose **Allow** or
   **Always Allow**.

## iPhone: put it on the home screen

1. Press and hold an empty spot on the home screen → **Edit** (top left) →
   **Add Widget**.
2. Search for **Shortcuts**. The **small** widget holds one shortcut, the
   **medium** one shows four. Tap **Add Widget**.
3. Press and hold the new widget → **Edit Widget** → pick your shortcut(s).

## iPhone: Control Center, lock screen, Siri

- **Control Center:** open it, tap **+** (top left) → **Add a Control** → **Shortcut** → choose one.
- **Siri:** say the shortcut's name: "Hey Siri, living room".
- **The app itself:** in Safari open `http://lights.local/` → **Share** →
  **Add to Home Screen**. It then opens full screen like an app.

## Android

Install **HTTP Shortcuts** (free, open source). Create a shortcut, set the method to **GET**
and paste one of the URLs above. You can then place it on the home screen as an icon or widget.
Chrome's **Add to Home screen** works for the app itself.
