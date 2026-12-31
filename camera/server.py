"""Body tracker server. Run: python3 server.py   then open http://localhost:8765

Reads the ESP32 ten times a second and decides between still, small movement
and walking. The camera page only works on this Mac. "Show on phone" also opens
a viewing page on your home Wi-Fi, behind a random link that changes each time.

If motion.local doesn't work: python3 server.py 192.168.0.28
"""
import collections
import http.server
import json
import math
import os
import secrets
import socket
import sys
import threading
import time
import urllib.request

ESP = sys.argv[1] if len(sys.argv) > 1 else "motion.local"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8765
HERE = os.path.dirname(os.path.abspath(__file__))
SAVED = os.path.join(HERE, "settings.json")

LEARN_WAIT, LEARN_TIME = 6, 12   # seconds to get ready, seconds recorded
SWITCH_AFTER = 0.5               # a new state must last this long to count

lock = threading.Lock()
settings = {"manual": False, "trigger": 1.5, "walk": 3.0, "turn": "auto"}
try:
    with open(SAVED) as f:
        settings.update({k: v for k, v in json.load(f).items() if k in settings})
except (OSError, ValueError):
    pass

live = {"score": 0.0, "level": 0.0, "state": "offline", "left": 0, "rate": 0}
learned = {}
learning = None
note = ""
frame, frame_time = None, 0.0
phone = None      # (server, link)


def save():
    with open(SAVED, "w") as f:
        json.dump(settings, f)


def percentile(values, p):
    values = sorted(values)
    return values[min(len(values) - 1, int(p * len(values)))]


def set_levels_from_recordings():
    """Puts each limit between the two recordings it has to separate."""
    global note
    if not all(learned.get(k) for k in ("still", "arms", "walk")):
        missing = [n for k, n in (("still", "still"), ("arms", "arms only"), ("walk", "walking"))
                   if not learned.get(k)]
        note = "Saved. Still to record: " + ", ".join(missing) + "."
        return
    still_high = max(0.05, percentile(learned["still"], 0.95))
    arms_mid = percentile(learned["arms"], 0.5)
    arms_high = percentile(learned["arms"], 0.85)
    walk_low = percentile(learned["walk"], 0.25)
    trigger = math.sqrt(still_high * max(arms_mid, still_high * 1.1))
    walk = math.sqrt(max(arms_high, 0.05) * max(walk_low, 0.05))
    settings.update(manual=True, trigger=round(trigger, 2), walk=round(max(walk, trigger * 1.1), 2))
    save()
    if walk_low > arms_high * 1.15:
        note = "Done. Arms and walking look clearly different here."
    else:
        note = "Arms and walking look too similar here, so expect mistakes. Try moving the ESP32."


def limits():
    if settings["manual"]:
        return settings["trigger"], settings["walk"]
    auto = live.get("auto") or 1.5
    return auto, auto * 2


def watch_esp():
    global learning
    address, history = None, collections.deque()
    candidate, since = None, 0.0
    host, _, port = ESP.partition(":")
    while True:
        started = time.time()
        try:
            # IPv4 only: the default .local lookup also waits 5 s for IPv6.
            address = address or socket.gethostbyname(host)
            with urllib.request.urlopen(f"http://{address}:{port or 80}/data", timeout=2) as r:
                d = json.load(r)
        except (OSError, ValueError):
            address = None
            history.clear()
            with lock:
                live["state"] = "offline"
            time.sleep(1)
            continue

        now = time.time()
        history.append((now, d["score"]))
        while now - history[0][0] > 1.0:
            history.popleft()
        level = sum(s for _, s in history) / len(history)
        with lock:
            live.update(score=d["score"], level=level, rate=d["rate"], left=d["left"])
            if d["cal"] == 2:
                live["auto"] = d["threshold"]
            if learning:
                if now > learning["start"]:
                    learning["values"].append(level)
                if now > learning["end"]:
                    learned[learning["kind"]] = learning["values"]
                    learning = None
                    set_levels_from_recordings()

            trigger, walk = limits()
            state = live["state"]
            if d["cal"] != 2 and not settings["manual"]:
                want = "calibrating"
            # Leaving a state takes a slightly lower level, to stop flickering.
            elif level > walk * (0.85 if state == "walk" else 1):
                want = "walk"
            elif level > trigger * (0.85 if state in ("walk", "move") else 1):
                want = "move"
            else:
                want = "still"
            if want != candidate:
                candidate, since = want, now
            if state in ("offline", "calibrating") or now - since >= SWITCH_AFTER:
                live["state"] = want
        time.sleep(max(0, 0.1 - (time.time() - started)))


def snapshot(on_mac):
    now = time.time()
    with lock:
        trigger, walk = limits()
        out = {k: live[k] for k in ("score", "level", "state", "left", "rate")}
        out.update(trigger=trigger, walk=walk, manual=settings["manual"], turn=settings["turn"],
                   note=note, learned=list(learned), learn=None, camera=now - frame_time < 3)
        if learning:
            waiting = now < learning["start"]
            end = learning["start"] if waiting else learning["end"]
            out["learn"] = {"kind": learning["kind"], "waiting": waiting,
                            "left": max(0, math.ceil(end - now))}
        if on_mac:
            out["link"] = phone[1] if phone else None
    return out


def change_settings(d):
    with lock:
        for k in ("trigger", "walk"):
            if k in d:
                value = float(d[k])
                if not math.isfinite(value):
                    raise ValueError(k)
                if not settings["manual"]:
                    settings["trigger"], settings["walk"] = limits()
                    settings["manual"] = True
                settings[k] = min(50.0, max(0.05, value))
        if "trigger" in d and settings["walk"] < settings["trigger"]:
            settings["walk"] = settings["trigger"]
        if "walk" in d and settings["trigger"] > settings["walk"]:
            settings["trigger"] = settings["walk"]
        if d.get("manual") is False:
            settings["manual"] = False
        if d.get("turn") in ("auto", "left", "right"):
            settings["turn"] = d["turn"]
        save()


def start_learning(d):
    global learning, note
    if d.get("kind") in ("still", "arms", "walk"):
        with lock:
            start = time.time() + LEARN_WAIT
            learning = {"kind": d["kind"], "start": start, "end": start + LEARN_TIME, "values": []}
            note = ""


def share(on):
    global phone, frame
    if phone:
        phone[0].shutdown()
        phone[0].server_close()
        phone = None
    frame = None
    if on:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("192.168.0.1", 9))      # sends nothing, just finds our address
            ip = s.getsockname()[0]
        key = secrets.token_hex(4)
        handler = type("PhoneHandler", (Handler,), {"key": key})
        server = http.server.ThreadingHTTPServer(("0.0.0.0", PORT + 1), handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        phone = (server, f"http://{ip}:{PORT + 1}/{key}/")


class Handler(http.server.BaseHTTPRequestHandler):
    key = None      # set only on the phone's server

    def reply(self, code, kind="text/plain", body=b""):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Referrer-Policy", "no-referrer")
        self.end_headers()
        self.wfile.write(body)

    def page(self):
        """The requested name, or None if this visitor isn't allowed."""
        path = self.path.split("?")[0]
        if self.key:
            start = f"/{self.key}/"
            return path[len(start):] if path.startswith(start) else None
        if self.headers.get("Host") not in (f"localhost:{PORT}", f"127.0.0.1:{PORT}"):
            return None
        return path[1:]

    def do_GET(self):
        name = self.page()
        if name == "":
            name = "phone.html" if self.key else "index.html"
        if name in ("index.html", "phone.html", "controls.js"):
            kind = "text/javascript" if name.endswith("js") else "text/html"
            with open(os.path.join(HERE, name), "rb") as f:
                self.reply(200, kind + "; charset=utf-8", f.read())
        elif name == "state":
            self.reply(200, "application/json", json.dumps(snapshot(not self.key)).encode())
        elif name == "frame" and frame and time.time() - frame_time < 3:
            self.reply(200, "image/jpeg", frame)
        else:
            self.reply(404)

    def do_POST(self):
        global frame, frame_time
        name = self.page()
        size = int(self.headers.get("Content-Length") or 0)
        # Other websites can't add this header, so they can't send commands.
        if name is None or self.headers.get("X-Tracker") != "1" or not 0 <= size <= 3_000_000:
            self.close_connection = True
            return self.reply(403)
        body = self.rfile.read(size)
        if name == "frame" and not self.key:
            if phone:
                frame, frame_time = body, time.time()
            return self.reply(204)
        try:
            d = json.loads(body or b"{}")
            if name == "settings":
                change_settings(d)
            elif name == "learn":
                start_learning(d)
            elif name == "share" and not self.key:
                share(bool(d.get("on")))
            else:
                return self.reply(404)
        except (ValueError, TypeError, AttributeError):
            return self.reply(400)
        except OSError as e:
            return self.reply(500, body=str(e).encode())
        self.reply(204)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    threading.Thread(target=watch_esp, daemon=True).start()
    print(f"Open http://localhost:{PORT}", flush=True)
    http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
