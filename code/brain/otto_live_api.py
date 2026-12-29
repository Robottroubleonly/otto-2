"""otto_live_api.py - the small set of tools the abilities use (see live/abilities.py)"""
import json, threading, time
from pathlib import Path

LIVE = Path(__file__).resolve().parent / "live"
ABILITIES = {}                       # name -> (what Otto knows about it, function)
LOOK_LIMITS = {"turn": (0, 3), "r": (10, 58), "dx": (20, 90), "y": (82, 127), "lidtop": (0, 100), "lidlow": (0, 100), "slant": (-20, 20),
               "px": (-30, 30), "py": (-30, 30), "size": (0, 50), "blink": (0, 1), "volume": (0.05, 0.8)}   # the same limits as in the robot
COLOURS = ("eye", "pupil", "back")


def ability(about):
    """@ability("what it does, and what the value means")"""
    def add(f):
        ABILITIES[f.__name__] = (about, f); return f
    return add


def rgb565(c):
    c = c.lstrip("#"); r, g, b = (int(c[i:i + 2], 16) for i in (0, 2, 4))
    return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3


def picture_bytes(img):
    """Any PIL image -> 240 x 240 RGB565, high byte first, the way the screen wants it."""
    import numpy as np
    a = np.asarray(img.convert("RGB").resize((240, 240)), dtype=np.uint16)
    v = (a[..., 0] >> 3) << 11 | (a[..., 1] >> 2) << 5 | a[..., 2] >> 3
    return v.astype(">u2").tobytes()


class Robot:
    """What the robot should look like and do. The robot asks for it about once a second (GET /next)."""
    def __init__(self):
        self.lock = threading.RLock(); self.base = int(time.time()) % 1000000 * 100   # numbers always grow, also after a restart of this program
        self.rev = self.base; self.say_id = 0; self.sounds = {}; self.pic_id = 0; self.pics = {}; self.tune_id = 0; self.tune_text = ""; self.move_id = 0; self.move_text = ""
        self.over = None; self.over_id = 0; self.pic_on = 0; self.pending = []   # pending = clocks that start when the robot has seen the change
        self.settings = json.loads((LIVE / "look.json").read_text(encoding="utf-8")); self.voice_now = json.loads((LIVE / "voice.json").read_text(encoding="utf-8"))

    @staticmethod
    def _clean(kw):
        out = {}
        for k, v in kw.items():
            if k in COLOURS: rgb565(v); out[k] = v
            elif k in LOOK_LIMITS: lo, hi = LOOK_LIMITS[k]; v = min(hi, max(lo, float(v))); out[k] = round(v, 2) if k == "volume" else int(v)
            else: raise ValueError(f"unknown setting {k!r}; known: {', '.join(list(LOOK_LIMITS) + list(COLOURS))}")
        return out

    def look(self, **kw):
        with self.lock:
            self.settings.update(self._clean(kw)); self.over = None; self.rev += 1
            (LIVE / "look.json").write_text(json.dumps(self.settings), encoding="utf-8")

    def flash(self, seconds, **kw):
        with self.lock:
            self.over = self._clean(kw); self.over_id += 1; n = self.over_id; self.rev += 1
        def back():
            with self.lock:
                if self.over_id == n and self.over is not None: self.over = None; self.rev += 1
        with self.lock: self.pending.append((max(0.9, seconds), back))   # counted from the moment the robot fetches it, not from now

    def tune(self, notes):
        for n in notes.split(","): hz, ms = n.split(":"); int(hz), int(ms)
        with self.lock: self.tune_id = max(self.tune_id + 1, self.base); self.tune_text = notes; self.rev += 1

    def move(self, order):
        """A short leg order for the robot (build 6+): "walk:4", "back:2" or "center". The robot caps it at 6 steps."""
        parts = order.split(":"); name = parts[0]
        if name not in ("walk", "back", "center", "left", "right"): raise ValueError(f"unknown move {name!r}")
        nums = [str(int(float(x))) for x in parts[1:5]]          # steps, period ms, leg degrees, foot degrees (robot clamps them)
        with self.lock: self.move_id = max(self.move_id + 1, self.base); self.move_text = ":".join([name] + nums); self.rev += 1

    def trims(self, a, b, c, d):
        """Middle correction in degrees for left leg, right leg, left foot, right foot (build 7+), each -25..25."""
        with self.lock: self.settings["trims"] = ",".join(str(max(-25, min(25, int(x)))) for x in (a, b, c, d)); self.rev += 1

    def picture(self, img, seconds=3):
        data = picture_bytes(img)
        with self.lock:
            self.pic_id = max(self.pic_id + 1, self.base); n = self.pic_id; self.pics = {n: data}; self.rev += 1; self.pic_on = n
        if seconds:
            def back():
                with self.lock:
                    if self.pic_on == n: self.eyes()
            with self.lock: self.pending.append((seconds + 0.4, back))

    def eyes(self):
        with self.lock: self.pic_on = 0; self.rev += 1

    def voice(self, **kw):
        with self.lock:
            for k in kw:
                if k not in ("name", "rate", "pitch", "robot"): raise ValueError(f"unknown voice setting {k!r}")
            self.voice_now.update(kw); (LIVE / "voice.json").write_text(json.dumps(self.voice_now), encoding="utf-8")

    def later(self, seconds, f):
        t = threading.Timer(seconds, f); t.daemon = True; t.start()

    def add_sound(self, pcm):
        with self.lock: self.say_id = max(self.say_id + 1, self.base); self.sounds = {self.say_id: pcm}; self.rev += 1

    def next_text(self, build, robot=False):
        """The robot's shopping list, one name=value on each line. robot=True only when the robot itself asks."""
        with self.lock:
            if robot:
                for s, f in self.pending: self.later(s, f)
                self.pending = []
            s = dict(self.settings); s.update(self.over or {})
            L = ["otto1", f"rev={self.rev}"] + [f"{k}={rgb565(v) if k in COLOURS else v}" for k, v in s.items()]
            L += [f"pic={self.pic_on}", f"say={self.say_id}", f"tuneid={self.tune_id}", f"tune={self.tune_text}", f"moveid={self.move_id}", f"move={self.move_text}", f"fw={build}"]
            return "\n".join(L) + "\n"
