"""abilities.py - everything Otto 2 can DO besides talking. Add your own: one function is one ability.

It is read again by otto_live.py the moment it is saved: no restart, no cable. A mistake in it never stops Otto; the old
version stays in use and the error is printed.

One ability = one function with @ability. The text in quotes is what Otto himself knows about it, so he can use it later
on his own. The function gets the robot "o" and one text value (may be "").
  o.look(turn=3, eye="#33CCFF", blink=1, ...)   change settings that stay (names: see look_start.json; slant only shows together with lidtop 25-40)
  o.flash(1.5, slant=12, lidtop=30)             the same, but it goes back after so many seconds
  o.tune("660:120,880:200,0:80")                notes: pitch in Hz : length in ms, 0 = pause
  o.picture(image, seconds=3)                   any 240 x 240 PIL image over the whole face, 0 seconds = until o.eyes()
  o.eyes()                                      back to the eyes
  o.voice(pitch=4, rate=1, robot=0.3, name=...) how he sounds from the next sentence on
  o.later(2.0, function)                        do something a little later
"""
from otto_live_api import ability   # noqa: F401  (used by the abilities below)



@ability("Turn the eyes upright. The screen sits sideways in the head, so the picture must be turned a quarter. Value: none.")
def straighten_eyes(o, value=""):
    o.look(turn=1)          # 1 quarter turn. Turn 3 was upside down: the mouth bar ended up above the eyes like eyebrows


FACES = {   # eyelids in % of the eye, slant >0 = inner corners down (angry), <0 = outer corners down (sad)
    "happy":     dict(lidlow=45, r=44),                          # lower lids up = smiling eyes
    "surprised": dict(r=56, size=10),                            # big round eyes, tiny pupils
    "sleepy":    dict(lidtop=62, py=8),                          # heavy lids, looking down
    "smug":      dict(lidtop=38, lidlow=30, slant=-8, px=14),    # half closed, side glance
    "angry":     dict(lidtop=32, slant=16, eye="#FF6A3D"),
    "sad":       dict(lidtop=30, slant=-16, py=10),
    "jealous":   dict(lidtop=36, lidlow=22, slant=6, px=16, eye="#7CFF4D"),   # green with envy, narrowed, side glance
}


@ability("Show a facial expression for about 4 seconds. Value: happy, surprised, sleepy, smug, angry, sad or jealous "
         "(green narrowed eyes glancing sideways: use it when Otto 1 walks or gets praised).")
def face(o, value=""):
    name = (value or "happy").strip().lower()
    o.flash(4, **FACES.get(name, FACES["happy"]))


def _face_picture(eye="#FFFFFF", slant=0, extra=None):
    """Otto's own two eyes drawn as a picture, so things can be added around them (mustache, spikes)."""
    from PIL import Image, ImageDraw
    img = Image.new("RGB", (240, 240), "black"); d = ImageDraw.Draw(img)
    for cx in (72, 168):
        d.ellipse((cx - 42, 58, cx + 42, 142), fill=eye)
        d.ellipse((cx - 14, 90, cx + 14, 118), fill="black")
        if slant:                                     # a lid cut at an angle: inner corner down = fierce
            inner = 1 if cx < 120 else -1
            d.polygon([(cx - 46, 50), (cx + 46, 50), (cx + 46, 58 + slant * (1 + inner)), (cx - 46, 58 + slant * (1 - inner))], fill="black")
    if extra: extra(d)
    return img


@ability("Grow a big curly mustache under the eyes for a while. Value: seconds, default 6.")
def mustache(o, value=""):
    def draw(d):
        brown = "#B07A3C"
        d.chord((62, 150, 122, 200), 180, 360, fill=brown)          # left half
        d.chord((118, 150, 178, 200), 180, 360, fill=brown)         # right half
        d.ellipse((44, 160, 70, 186), outline=brown, width=7)       # left curl
        d.ellipse((170, 160, 196, 186), outline=brown, width=7)     # right curl
        d.rectangle((44, 173, 70, 190), fill="black"); d.rectangle((170, 173, 196, 190), fill="black")
    o.picture(_face_picture(extra=draw), seconds=float(value or 6))


@ability("Power up: golden glowing eyes, spiky golden hair on top and a rising sound. Value: seconds, default 5.")
def power_up(o, value=""):
    def draw(d):
        gold = "#FFD21F"
        for i, x in enumerate(range(20, 240, 40)):                  # spikes along the top edge
            h = 42 if i % 2 else 30
            d.polygon([(x - 22, 48), (x + 22, 48), (x + 6, 48 - h)], fill=gold)
    o.tune("392:90,523:90,659:90,784:120,1047:260")
    o.picture(_face_picture(eye="#FFE45C", slant=10, extra=draw), seconds=float(value or 5))


@ability("Stay golden for good: golden fierce eyes that keep blinking and listening. Value: on (default) or off.")
def stay_golden(o, value=""):
    if (value or "on").strip().lower() in ("off", "no", "0"):
        o.look(eye="#FFFFFF", lidtop=0, slant=0)
    else:
        o.look(eye="#FFE45C", lidtop=30, slant=10)     # a picture would stop blinking and listening, so the live eyes turn gold instead


@ability("Play Otto's own short heroic theme tune, for entering a room, greeting or powering up. Value: none.")
def theme_tune(o, value=""):
    # an original fanfare: G C E G . E G (C)
    o.tune("392:140,523:140,659:140,784:260,0:80,659:120,784:420,0:60,1047:520")
    o.flash(2.5, lidlow=40)                               # proud, smiling eyes while it plays


@ability("Show ALL faces one after another (happy, surprised, sleepy, smug, angry, sad, jealous), 2.5 s each, then back. Use this instead of several face calls at once. Value: none.")
def all_faces(o, value=""):
    for i, name in enumerate(FACES):
        o.later(i * 2.5, lambda n=name: o.flash(2.3, **FACES[n]))


# ---- the computer, by voice: ONLY this fixed list, nothing else can be started ----
PC_SITES = {"youtube": "https://www.youtube.com", "channel": "https://www.youtube.com/@RobotTrouble", "music": "https://music.youtube.com"}
PC_KEYS = {"play": 0xB3, "pause": 0xB3, "next": 0xB0, "previous": 0xB1, "volume up": 0xAF, "volume down": 0xAE, "mute": 0xAD}   # Windows media keys


@ability("Control Boss's computer, only these: play, pause, next, previous, volume up, volume down, mute (media keys), "
         "or open youtube, channel (the Robot Trouble channel) or music. Value: one of those words.")
def pc(o, value=""):
    import ctypes, webbrowser
    v = (value or "").strip().lower()
    if v in PC_SITES:
        webbrowser.open(PC_SITES[v])
    elif v in PC_KEYS:
        for _ in range(5 if v.startswith("volume") else 1):          # one volume press is only 2 %, so press 5 times
            ctypes.windll.user32.keybd_event(PC_KEYS[v], 0, 0, 0); ctypes.windll.user32.keybd_event(PC_KEYS[v], 0, 2, 0)
    else:
        raise ValueError(f"not on the list: {v!r}")


# ---- legs (robot program 7+). The robot itself caps every order at 6 steps and stops if a hand is in front of his face.
# GAIT = the walk the Programmer tunes: period ms per step, leg swing degrees, foot tilt degrees.
GAIT = {"period": 1800, "leg": 18, "foot": -6}   # tuned on our robot. He walks backward? Change -6 to 6. He tips over? Smaller leg and foot numbers.


import time as _time
_busy_until = [0.0]


def _order(o, text, seconds):
    now = _time.time(); wait = max(0.0, _busy_until[0] - now)
    if wait: o.later(wait, lambda: o.move(text))
    else: o.move(text)
    _busy_until[0] = now + wait + seconds + 2.0          # + robot fetch (~1 s), motors on and off (~1 s)


@ability("Walk FORWARD without stopping. Value: steps 1-15, default 2. If Boss says it went the wrong way, use walk_back.")
def walk(o, value=""):
    n = max(1, min(15, int(value or 2)))
    while n > 0:
        k = min(15, n); n -= k
        _order(o, f"walk:{k}:{GAIT['period']}:{GAIT['leg']}:{GAIT['foot']}", k * GAIT["period"] / 1000)


@ability("Walk BACKWARD a few steps. Value: steps 1-6, default 2.")
def walk_back(o, value=""):
    n = int(value or 2); _order(o, f"back:{n}:{GAIT['period']}:{GAIT['leg']}:{GAIT['foot']}", n * GAIT["period"] / 1000)


@ability("Stand with both legs and feet in the middle position for a moment (a safe first test). Value: none.")
def stand_straight(o, value=""):
    _order(o, "center", 1.5)


@ability("PROGRAMMER ONLY, never use it yourself: motor middle corrections 'leftleg,rightleg,leftfoot,rightfoot' in degrees.")
def set_trims(o, value=""):
    o.trims(*[int(x) for x in value.split(",")])


@ability("Turn LEFT while walking . Value: steps 1-6, default 3.")
def turn_left(o, value=""):
    n = int(value or 3); _order(o, f"left:{n}:{GAIT['period']}:{GAIT['leg']}:{GAIT['foot']}", n * GAIT["period"] / 1000)


@ability("Turn RIGHT while walking . Value: steps 1-6, default 3.")
def turn_right(o, value=""):
    n = int(value or 3); _order(o, f"right:{n}:{GAIT['period']}:{GAIT['leg']}:{GAIT['foot']}", n * GAIT["period"] / 1000)


# ---- the race and ordering his own parts ----
def _font(size):
    from PIL import ImageFont
    for name in ("bahnschrift.ttf", "arialbd.ttf"):
        try: return ImageFont.truetype("C:/Windows/Fonts/" + name, size)
        except OSError: pass
    return ImageFont.load_default()


def _race_flag():
    from PIL import Image, ImageDraw
    img = Image.new("RGB", (240, 240), "black"); d = ImageDraw.Draw(img)
    for r in range(4):                                             # chequered flag band
        for c in range(12):
            if (r + c) % 2 == 0: d.rectangle((c * 20, 30 + r * 20, c * 20 + 19, 49 + r * 20), fill="white")
    d.text((120, 175), "RACE", fill="#FFC43D", font=_font(70), anchor="mm")
    return img


@ability("Start a RACE (against Otto 1 or anyone): a race flag on the face, a 3-2-1-GO countdown, then walk forward. "
         "ONLY when Boss clearly asks for a race in that sentence. Value: steps 1-15, default 15.")
def race(o, value=""):
    n = max(1, min(15, int(value or 15)))
    o.picture(_race_flag(), seconds=4.2)
    o.tune("880:160,0:840,880:160,0:840,880:160,0:840,1320:600")      # 3 . 2 . 1 . GO
    o.later(3.0, lambda: _order(o, f"walk:{n}:{GAIT['period']}:{GAIT['leg']}:{GAIT['foot']}", n * GAIT["period"] / 1000))


from pathlib import Path as _Path
PRINT_DIR = _Path(__file__).resolve().parents[3] / "stl"     # code/brain/live -> stl
PARTS = {   # what Otto can order for himself; "file" = a print the Programmer made AND checked. Missing file = still being drawn.
    "shoes": dict(label="BIG SHOES", file="extra_big_shoe_left.stl"),
    "trophy": dict(label="WINNER TROPHY", file="extra_trophy.stl"),   # gold cup with "OTTO 2" on it (vanity, before the race)
}
_READY = [k for k, p in PARTS.items() if (PRINT_DIR / p["file"]).exists()]   # read again whenever this file is saved


def _blueprint(key, label, ready):
    """A blueprint on the face: blue paper, grid, the part in white lines. A real render (live/parts/<key>.png) wins if it exists."""
    from PIL import Image, ImageDraw
    img = Image.new("RGB", (240, 240), "#123A73"); d = ImageDraw.Draw(img)
    for x in range(0, 240, 20): d.line((x, 0, x, 240), fill="#1E4E8F")
    for y in range(0, 240, 20): d.line((0, y, 240, y), fill="#1E4E8F")
    render = _Path(__file__).with_name("parts") / f"{key}.png"
    if render.exists():
        pic = Image.open(render).convert("RGB"); pic.thumbnail((200, 150)); img.paste(pic, ((240 - pic.width) // 2, 30))
    elif key == "shoes":
        for cx in (75, 165):                                        # new big soles, the old feet dashed inside
            d.rounded_rectangle((cx - 38, 30, cx + 38, 170), 14, outline="white", width=4)
            for y in range(70, 140, 12): d.line((cx - 20, y, cx - 20, y + 6), fill="#9CC3FF", width=2); d.line((cx + 20, y, cx + 20, y + 6), fill="#9CC3FF", width=2)
    else:
        for s in (-1, 1):                                           # two mitten arms
            cx = 120 + s * 55
            d.rounded_rectangle((cx - 12, 40, cx + 12, 140), 12, outline="white", width=4)
            d.ellipse((cx - 20, 132, cx + 20, 172), outline="white", width=4)
    d.text((120, 192), label, fill="white", font=_font(30), anchor="mm")
    d.text((120, 222), "ORDERED" if ready else "BEING DRAWN", fill="#FFC43D", font=_font(20), anchor="mm")
    return img


@ability("Order yourself a new printed body part, an upgrade. Value: shoes (big slip-on shoes over your feet, so you stop tipping and losing races) "
         "or trophy (a gold winner's cup with OTTO 2 already written on it). Shows the blueprint on your face and puts the order in "
         "Boss's print list. You never start the printer yourself: Boss decides when it prints. Use it when Boss agrees or asks "
         "what you want. Ready to print right now: " + (", ".join(_READY) or "nothing yet, the Programmer is still drawing both") + ".")
def order_part(o, value=""):
    import json, time
    v = (value or "shoes").strip().lower()
    key = ("shoes" if any(w in v for w in ("feet", "foot", "shoe", "sole", "boot"))
           else "trophy" if any(w in v for w in ("troph", "cup", "medal", "prize")) else v)
    part = PARTS.get(key)
    if part is None: raise ValueError(f"no such part {key!r}; known: {', '.join(PARTS)}")
    ready = (PRINT_DIR / part["file"]).exists()
    o.picture(_blueprint(key, part["label"], ready), seconds=6)
    o.tune("1568:70,2093:240")                                      # ka-ching
    with open(_Path(__file__).with_name("orders.jsonl"), "a", encoding="utf-8") as f:
        f.write(json.dumps({"at": time.strftime("%Y-%m-%d %H:%M:%S"), "part": key, "file": part["file"] if ready else None}) + "\n")
    print(f"[ORDER] Otto ordered {key}: {'ready to print, waiting for Boss' if ready else 'not drawn yet'}")


@ability("Show the race score on your face for 6 seconds, Otto 1 on the left, you on the right. ONLY when Boss asks for the score "
         "in that sentence, and use the numbers HE says. Value: 'otto1:otto2', for example '1:0'.")
def score(o, value=""):
    from PIL import Image, ImageDraw
    a, b = [int(x) for x in (value or "0:0").replace("-", ":").split(":")[:2]]
    img = Image.new("RGB", (240, 240), "black"); d = ImageDraw.Draw(img)
    d.text((60, 45), "OTTO 1", fill="#9CC3FF", font=_font(26), anchor="mm"); d.text((180, 45), "OTTO 2", fill="#FFC43D", font=_font(26), anchor="mm")
    d.text((60, 135), str(a), fill="white", font=_font(110), anchor="mm"); d.text((180, 135), str(b), fill="white", font=_font(110), anchor="mm")
    d.text((120, 130), ":", fill="white", font=_font(80), anchor="mm")
    o.picture(img, seconds=6)
