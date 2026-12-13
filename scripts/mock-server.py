#!/usr/bin/env python3
"""Fake hub for testing main/web/index.html on a laptop, without a board.

Mirrors the JSON shapes and query parameters of main/web.cpp.
Usage: python3 scripts/mock-server.py [--port 8080] [--paired 5]
Then open http://localhost:8080/ (or the laptop's IP from a phone).
"""
import argparse
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

WEB = Path(__file__).resolve().parent.parent / "main" / "web"
LAMPS, GROUPS, SCENES = 5, 6, 6
lock = threading.Lock()


def make_state(paired):
    lamps = [dict(id=i, name=f"Lamp {i + 1}", paired=int(i < paired), online=int(i < paired), on=0, level=60,
                  color=1, white=1, mode=2, kelvin=2700, kmin=2202, kmax=4000, hue=0, sat=0, pending=0, until=0)
             for i in range(LAMPS)]
    scenes = [None] * SCENES
    scenes[0] = dict(name="Cosy", lamps=[dict(on=1, level=35, mode=2, kelvin=2200, hue=0, sat=0)] * LAMPS)
    scenes[1] = dict(name="Bright", lamps=[dict(on=1, level=100, mode=2, kelvin=4000, hue=0, sat=0)] * LAMPS)
    return dict(lamps=lamps, groups=[None] * GROUPS, scenes=scenes, remote_group=[-1, -1], colors=[None] * 8)


S = None


def paired_mask():
    return sum(1 << l["id"] for l in S["lamps"] if l["paired"])


def parse_target(t):
    if t == "all":
        return paired_mask()
    for word, count in (("lamp", LAMPS), ("group", GROUPS)):
        if t.startswith(word):
            rest = t[len(word):]
            zero = rest.startswith(":")
            rest = rest[1:] if zero else rest
            if not rest.isdigit():
                return None
            i = int(rest) - (0 if zero else 1)
            if not 0 <= i < count:
                return None
            if word == "lamp":
                return (1 << i) & paired_mask()
            g = S["groups"][i]
            return g["members"] & paired_mask() if g else None
    return None


def any_on(mask):
    return any(l["on"] for l in S["lamps"] if mask & (1 << l["id"]) and l["paired"])


def apply(mask, on=-1, toggle=False, level=-1, kelvin=-1, hue=-1, sat=-1):
    if toggle:
        on = 0 if any_on(mask) else 1
    for l in S["lamps"]:
        if not (mask & (1 << l["id"])) or not l["paired"]:
            continue
        l["pending"], l["until"] = 1, time.time() + 0.6
        if on == 0 or level == 0:
            l["on"] = 0
            continue
        if kelvin > 0:
            l.update(mode=2, kelvin=max(l["kmin"], min(l["kmax"], kelvin)))
        if hue >= 0 or sat >= 0:
            l.update(mode=0, hue=hue if hue >= 0 else l["hue"], sat=sat if sat >= 0 else 100)
        if level > 0:
            l.update(on=1, level=min(level, 100))
        elif on == 1:
            l["on"] = 1


def state_json():
    now = time.time()
    lamps = []
    for l in S["lamps"]:
        if l["pending"] and now > l["until"]:
            l["pending"] = 0
        lamps.append({k: v for k, v in l.items() if k != "until"})
    groups = [dict(id=i, name=g["name"], members=g["members"], on=int(any_on(g["members"])))
              for i, g in enumerate(S["groups"]) if g]
    scenes = [dict(id=i, name=s["name"]) for i, s in enumerate(S["scenes"]) if s]
    remotes = [dict(id=i, paired=0, online=0, group=g) for i, g in enumerate(S["remote_group"])]
    colors = [dict(id=i, **c) for i, c in enumerate(S["colors"]) if c]
    hub = dict(thread=4, threadChannel=25, wifiChannel=1, rssi=-55, heap=98000, pairing=False)
    return dict(hub=hub, lamps=lamps, groups=groups, scenes=scenes, colors=colors, remotes=remotes, allOn=int(any_on(paired_mask())))


class Handler(BaseHTTPRequestHandler):
    def reply(self, code, body, ctype="application/json"):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def bad(self, why):
        self.reply(400, dict(ok=False, error=why))

    def handle_any(self, method):
        url = urlparse(self.path)
        q = {k: v[0] for k, v in parse_qs(url.query, keep_blank_values=True).items()}

        def num(key):
            try:
                return int(q[key])
            except (KeyError, ValueError):
                return None

        p = url.path
        if method == "GET" and p == "/":
            return self.reply(200, (WEB / "index.html").read_bytes(), "text/html; charset=utf-8")
        if method == "GET" and p in ("/icon.png", "/apple-touch-icon.png"):
            return self.reply(200, (WEB / "icon.png").read_bytes(), "image/png")
        if method == "GET" and p == "/manifest.webmanifest":
            return self.reply(200, dict(name="Lights", start_url="/", display="standalone"), "application/manifest+json")
        with lock:
            if method == "GET" and p == "/api/state":
                return self.reply(200, state_json())
            if p == "/api/set":
                mask = parse_target(q.get("target", "all"))
                if mask is None:
                    return self.bad("unknown target")
                args = {}
                for key in ("level", "kelvin", "hue", "sat"):
                    if num(key) is not None:
                        args[key] = num(key)
                if num("on") is not None:
                    args["on"] = 1 if num("on") else 0
                if num("toggle"):
                    args["toggle"] = True
                if "hue" in args:
                    args["hue"] %= 360
                apply(mask, **args)
                return self.reply(200, dict(ok=True))
            if p == "/api/scene/apply":
                i = num("id")
                if i is None or not 0 <= i < SCENES or not S["scenes"][i]:
                    return self.bad("id")
                for n, sl in enumerate(S["scenes"][i]["lamps"]):
                    if sl is None:
                        continue
                    if not sl["on"]:
                        apply(1 << n, on=0)
                    elif sl["mode"] == 2:
                        apply(1 << n, level=sl["level"], kelvin=sl["kelvin"])
                    else:
                        apply(1 << n, level=sl["level"], hue=sl["hue"], sat=sl["sat"])
                return self.reply(200, dict(ok=True))
            if method != "POST":
                return self.reply(404, dict(ok=False, error="not found"))
            if p == "/api/scene/save":
                i = num("id")
                if i is None or not 0 <= i < SCENES:
                    return self.bad("id")
                old = S["scenes"][i]
                name = q.get("name") or (old["name"] if old else f"Scene {i + 1}")
                lamps = [dict(on=l["on"], level=l["level"], mode=l["mode"], kelvin=l["kelvin"], hue=l["hue"],
                              sat=l["sat"]) if l["paired"] else None for l in S["lamps"]]
                S["scenes"][i] = dict(name=name[:23], lamps=lamps)
                return self.reply(200, dict(ok=True))
            if p == "/api/scene/delete":
                i = num("id")
                if i is None or not 0 <= i < SCENES:
                    return self.bad("id")
                S["scenes"][i] = None
                return self.reply(200, dict(ok=True))
            if p == "/api/group/save":
                i, members, name = num("id"), num("members"), q.get("name", "")
                if members is None or not name:
                    return self.bad("name/members")
                if i is None or i < 0:
                    i = next((n for n, g in enumerate(S["groups"]) if not g), -1)
                if not 0 <= i < GROUPS:
                    return self.bad("no free group")
                S["groups"][i] = dict(name=name[:23], members=members & 0x1F)
                return self.reply(200, dict(ok=True))
            if p == "/api/group/delete":
                i = num("id")
                if i is None or not 0 <= i < GROUPS:
                    return self.bad("id")
                S["groups"][i] = None
                S["remote_group"] = [-1 if g == i else g for g in S["remote_group"]]
                return self.reply(200, dict(ok=True))
            if p == "/api/color/save":
                if num("kelvin") is not None:
                    c = dict(k=max(1000, min(10000, num("kelvin"))))
                elif num("hue") is not None:
                    c = dict(h=num("hue") % 360, s=max(0, min(100, num("sat") if num("sat") is not None else 100)))
                else:
                    return self.bad("kelvin or hue")
                if c in S["colors"]:
                    return self.reply(200, dict(ok=True))
                if None not in S["colors"]:
                    return self.bad("full")
                S["colors"][S["colors"].index(None)] = c
                return self.reply(200, dict(ok=True))
            if p == "/api/color/delete":
                i = num("id")
                if i is None or not 0 <= i < 8:
                    return self.bad("id")
                S["colors"][i] = None
                return self.reply(200, dict(ok=True))
            if p == "/api/lamp/rename":
                i, name = num("id"), q.get("name", "")
                if i is None or not 0 <= i < LAMPS or not name:
                    return self.bad("id/name")
                S["lamps"][i]["name"] = name[:23]
                return self.reply(200, dict(ok=True))
            if p == "/api/remote/group":
                i, g = num("id"), num("group")
                if i is None or g is None or not 0 <= i < 2 or not -1 <= g < GROUPS:
                    return self.bad("id/group")
                S["remote_group"][i] = g
                return self.reply(200, dict(ok=True))
        self.reply(404, dict(ok=False, error="not found"))

    def do_GET(self):
        self.handle_any("GET")

    def do_POST(self):
        self.handle_any("POST")

    def log_message(self, fmt, *args):
        print(self.command, self.path)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--paired", type=int, default=5, help="number of paired lamps (0..5)")
    a = ap.parse_args()
    S = make_state(max(0, min(LAMPS, a.paired)))
    print(f"Mock hub on http://localhost:{a.port}/")
    ThreadingHTTPServer(("0.0.0.0", a.port), Handler).serve_forever()
