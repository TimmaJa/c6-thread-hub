# Let Claude set it up for you

Claude Code runs every command; you only plug things in and screw in bulbs. You don't need to
be a programmer.

## What you need

- The hardware from [HARDWARE.md](HARDWARE.md), and the bulbs' pairing codes (see
  [GUIDE.md, step 0](GUIDE.md#0-collect-this-first)).
- **Claude Code**, which can run commands on your computer (the normal Claude chat in the
  browser can't talk to a USB board). Get it at <https://claude.com/claude-code>: the desktop
  app (use the **Code** tab) or the command-line version both work. It needs a paid Claude plan (or an Anthropic API account).
- A Mac, Linux or Windows computer with about 10 GB free. Mac is the tested path.

## Steps

1. **Download this project.** On the GitHub page: green **Code** button → **Download ZIP**, and
   unzip it somewhere easy like your Desktop. (Or `git clone` it if you know git.)
2. **Open the folder in Claude Code.** Desktop app: **Code** tab → choose the unzipped folder.
   Command line: `cd` into the folder and run `claude`.
3. **Plug in the board** directly into your computer with a data cable (no dock or USB hub).
   No board yet? Paste the prompt anyway: Claude can install and build everything first.
4. **Paste the prompt below** and follow along. Claude asks before anything risky (like erasing
   the board) and tells you when to plug, power or screw something in.

## The prompt

```text
I want to replace my IKEA hub with this ESP32-C6 firmware. Read CLAUDE.md and docs/GUIDE.md,
then take me through the whole setup, doing all the technical work yourself:

1. Check my computer (OS, free disk space), install the pinned toolchain with the right setup
   script and build the firmware. Run long steps in the background and tell me roughly how
   long they take.
2. While that runs, ask me for what you need, one thing at a time:
   - how many lamps I have, which number goes where, and which lamps form a room
   - my Wi-Fi name, and my 2.4 GHz Wi-Fi channel if I can find it (explain how for my
     computer or phone, as in the guide)
   Ask for each pairing code and the Wi-Fi password only when you need it. If I want them
   saved, put them in setup-private.md, never anywhere else.
3. When my board is plugged in: find the ports, explain what you're about to do, ask my OK
   before the first-install erase, flash, and tell me when to unplug and re-plug.
4. Check the hub, set the Thread channel, then pair my lamps one by one. Tell me exactly when
   to power each bulb and where to hold the hub, and after each lamp switch it off and on so I
   can confirm it works.
5. Connect the hub to my Wi-Fi, give me the app address, set my lamp names and rooms, and show
   me how to add the app and a widget for each room to my phone.
6. Finally tell me how to move the hub to a charger, and check that all lamps come back.

Explain things simply, keep me posted on progress, and stop and ask if something unexpected
happens instead of guessing.
```

## Tips

- **It's slow at first.** Downloading and building the tools takes 30-60 minutes. Claude runs it
  in the background; you can collect your pairing codes in the meantime.
- **Re-plugging is normal.** After flashing, a Mac often needs the board unplugged and plugged back
  in before the console works again.
- **No board or bulbs at hand?** Claude can still build everything, and `scripts/mock-server.py`
  shows you the app with fake lamps.
- **Keep your codes and password private.** They stay on your computer; Claude is told never to
  put them in git or online.
