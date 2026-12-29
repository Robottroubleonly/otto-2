"""otto_live.py - Otto 2's brain. It runs on your computer (Windows) and talks to the robot over your home WiFi.
Whisper hears, Claude thinks, Windows speaks.
  live/character.md   who he is. Edit it and save: he changes with the next sentence.
  live/abilities.py   what he can do. Also read again the moment you save it.
  live/requests.jsonl what he cannot do yet: every such wish becomes one line here. Give it to the AI that writes your code.
  live/firmware/      build.txt (a number) + firmware.bin: a newer number than the robot's = he updates himself over WiFi.

Run:   python -X utf8 otto_live.py            (first fill in .env, see env.example.txt)
       python -X utf8 otto_live.py --no-llm   test without Claude: he repeats what he heard
From this computer only (127.0.0.1:8765):
  POST /text  body = words                      as if you had said them; add ?speak=1 and the robot says the answer too
  POST /do    body = "name" or "name: value"    use an ability without talking, for example  walk: 2
  GET  /state what the robot is told right now, and when he last asked
A sound copy of every talk is kept in talk-log/. Delete that folder whenever you like."""
import argparse, collections, hashlib, importlib, json, os, re, shutil, sys, threading, time, traceback, urllib.parse, wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import numpy as np

import otto_brain as old
import otto_live_api as api

HERE = Path(__file__).resolve().parent; LIVE = api.LIVE; RATE = old.RATE
HISTORY_TURNS = 14
SCHEMA = {"type": "object", "additionalProperties": False, "required": ["say", "do", "ask_programmer"], "properties": {
    "say": {"type": "string", "description": "What Otto says aloud, in English."},
    "do": {"type": "array", "items": {"type": "string"}, "description": "Abilities to use now, each as 'name' or 'name: value'. Only names from the list. Usually empty."},
    "ask_programmer": {"type": "string", "description": "Empty, or one precise sentence for the Programmer."}}}
RULES = """
ABILITIES YOU HAVE RIGHT NOW (besides talking and pupils that follow a hand):
{abilities}

WHAT TO DO WITH A WISH
- An ability above covers it: put it in "do" and say something short that fits. Use an ability on your own too when it makes the moment funnier, but rarely.
- A question about you ("why are your eyes sideways?") is not a wish: just answer it, "ask_programmer" stays empty.
- Boss asks for a CHANGE that no ability covers, but new code could make it (your face, eyes, colours, pictures on the screen, sounds, tunes, voice, manners, what you know, how you walk): write the wish in "ask_programmer" in one precise English sentence - that field is how your code gets rewritten. Aloud, say that you are rewriting your own code now (you and the AI that writes your code are the same AI, Claude). Never say "the Programmer". Never claim it is finished: you will be told when it is.
- It needs a new printed body part (big shoes, arms): use order_part if it is on the list, otherwise "ask_programmer". You never start the printer; Boss decides when it prints.
- Text in [square brackets] is not from Boss. It is news about your own new code or from your own body: react to it aloud, in character."""


class Ears(old.Ears):
    """Telling Whisper the language makes short sentences much more reliable. Another language: OTTO_LANG=de in .env"""
    def __init__(self):
        super().__init__(); self.lang = os.environ.get("OTTO_LANG", "en") or None

    def hear(self, pcm):
        audio = np.frombuffer(pcm, dtype="<i2").astype(np.float32) / 32768.0
        if audio.size < RATE // 3: return ""
        loud = float(np.sqrt(np.mean(audio * audio))); print(f"[ears] loud {loud:.4f}")
        if loud < old.QUIET_RMS: return ""
        peak = float(np.abs(audio).max()); audio = audio * min(8.0, 0.8 / max(peak, 1e-3))
        r = self.model.transcribe(audio, fp16=(self.device == "cuda"), language=self.lang, condition_on_previous_text=False, beam_size=5)
        segs = [s for s in r.get("segments", []) if s.get("no_speech_prob", 0) < 0.6 and s.get("avg_logprob", 0) > -1.0]
        t = " ".join(s["text"].strip() for s in segs).strip()
        if t.lower().strip(" .!?,") in old.NOISE_WORDS: return ""
        words = [w.strip(" .!?,").lower() for w in t.split() if w.strip(" .!?,")]
        if len(words) >= 3 and len(set(words)) <= 2: return ""    # "yes, yes, yes..." = Whisper making words out of noise
        return t


class Voice(old.Voice):
    """Windows' own voice, with pitch, speed and a robot effect that can be changed live. Free."""
    def __init__(self, robot):
        super().__init__(); self.robot = robot

    def speak(self, text):
        v = dict(self.robot.voice_now); self.voice = str(v["name"]).replace("'", ""); f = 2 ** (float(v["pitch"]) / 12)
        x = np.frombuffer(super().speak(text), dtype="<i2").astype(np.float32)
        speed = 1.08 ** float(v["rate"])                       # rate 0 = normal, +5 = about 1.5 times faster
        if abs(speed - 1) > 0.01: x = stretch(x, speed / f) if abs(f - 1) > 0.01 else stretch(x, speed)
        elif abs(f - 1) > 0.01: x = stretch(x, 1 / f)          # first longer, then played faster = higher, same length
        if abs(f - 1) > 0.01: x = np.interp(np.arange(0, len(x) - 1, f), np.arange(len(x)), x)
        w = float(v["robot"])
        if w > 0: x = x * (1 - w) + w * x * np.sin(2 * np.pi * 55 * np.arange(len(x)) / RATE) * 1.4
        return np.clip(x, -32767, 32767).astype("<i2").tobytes()


def stretch(x, speed, n=640):
    """Faster or slower without changing the pitch (overlapping short pieces, each moved to where it fits best)."""
    if len(x) < 4 * n: return x
    hop = n // 2; win = np.hanning(n).astype(np.float32); m = int(len(x) / speed / hop); out = np.zeros(m * hop + n, np.float32); norm = np.zeros_like(out); prev = 0
    for i in range(m):
        a = int(i * hop * speed)
        if i:
            want = x[prev + hop:prev + hop + hop]; lo = max(0, a - 160); zone = x[lo:a + 160 + hop]
            if len(want) == hop and len(zone) > hop: a = lo + int(np.argmax(np.correlate(zone, want, "valid")))
        seg = x[a:a + n]
        if len(seg) < n: break
        out[i * hop:i * hop + n] += seg * win; norm[i * hop:i * hop + n] += win; prev = a
    return out / np.maximum(norm, 0.3)


class Mind(old.Mind):
    """One request gives everything at once: the words, the abilities to use and the wish for the Programmer."""
    def __init__(self, use_llm, abilities):
        super().__init__(use_llm); self.abilities = abilities; pass
        if use_llm: self.client = self.client.with_options(timeout=18.0, max_retries=0)   # the robot waits 45 s in all

    def think(self, heard):
        if not self.use_llm: return {"say": f"I heard: {heard}", "do": [], "ask_programmer": ""}
        a = self.anthropic; plain = lambda t: {"say": t, "do": [], "ask_programmer": ""}
        listing = "\n".join(f"- {n}: {about}" for n, (about, _) in self.abilities().items()) or "- none yet"
        system = (LIVE / "character.md").read_text(encoding="utf-8") + RULES.format(abilities=listing)
        with self.lock:
            msgs = self.history + [{"role": "user", "content": heard}]
            try:
                r = self.client.beta.messages.create(model=self.model, max_tokens=4000, system=system, messages=msgs,
                    output_config={"effort": "low", "format": {"type": "json_schema", "schema": SCHEMA}},
                    betas=["server-side-fallback-2026-07-01"], fallbacks="default")
            except a.AuthenticationError: print("[mind] the API key was not accepted"); return plain("My brain has no key. Please check it.")
            except a.PermissionDeniedError as e: print(f"[mind] not allowed: {e.message}"); return plain("My brain is not allowed to answer.")
            except a.RateLimitError: print("[mind] rate limit"); return plain("Too many questions. Give me a moment.")
            except a.BadRequestError as e: print(f"[mind] bad request: {e.message}"); return plain("Something is wrong inside my brain.")
            except a.APIStatusError as e: print(f"[mind] API error {e.status_code}: {e.message}"); return plain("My brain is not answering. Try again.")
            except a.APIConnectionError: print("[mind] no connection to the API"); return plain("I have no internet right now.")
            if r.stop_reason == "refusal": return plain("I would rather not talk about that.")
            text = "".join(b.text for b in r.content if b.type == "text")
            try: d = json.loads(text); out = {"say": str(d["say"]).strip(), "do": [str(x) for x in d["do"]][:3], "ask_programmer": str(d["ask_programmer"]).strip()}
            except (ValueError, KeyError, TypeError): print(f"[mind] unreadable answer ({r.stop_reason}): {text[:200]!r}"); return plain("I lost my train of thought. Ask me again.")
            if not out["say"]: out["say"] = "I am not sure what to say."
            note = "".join(f" [used {x}]" for x in out["do"]) + (" [started rewriting my own code]" if out["ask_programmer"] else "")
            self.history = (msgs + [{"role": "assistant", "content": out["say"] + note}])[-2 * HISTORY_TURNS:]
            print(f"[mind] tokens in {r.usage.input_tokens} out {r.usage.output_tokens}"); return out


class Live:
    def __init__(self, use_llm=True):
        self.robot = api.Robot(); self.mod = None; self.stamp = 0; self.good = {}; self.reload()
        self.ears, self.mind, self.voice = Ears(), Mind(use_llm, self.abilities), Voice(self.robot)
        self.token = os.environ.get("OTTO_TOKEN", ""); self.limit = int(os.environ.get("OTTO_DAILY_LIMIT", "300")); self.day = ""; self.count = 0
        self.busy = threading.Lock(); self.miss = 0; self.last_seen = 0.0; self.robot_build = None

    # ---- abilities: read again when the file changes, keep the old ones if the new file is broken
    def reload(self):
        p = LIVE / "abilities.py"; s = p.stat().st_mtime_ns
        if s == self.stamp: return
        self.stamp = s; before = dict(api.ABILITIES); api.ABILITIES.clear()
        try:
            sys.path.insert(0, str(LIVE)) if str(LIVE) not in sys.path else None
            ns = {"__name__": "abilities", "__file__": str(p)}; exec(compile(p.read_text(encoding="utf-8"), str(p), "exec"), ns)
            new = [n for n in api.ABILITIES if n not in self.good]; self.good = dict(api.ABILITIES); self.keep("code.py", p.read_bytes()); self.log({"source": "program", "new": new, "all": list(self.good)}); print(f"[abilities] {', '.join(self.good) or 'none yet'}")
        except Exception:
            api.ABILITIES.clear(); api.ABILITIES.update(before); self.good = before; print("[abilities] ERROR, the old ones stay:\n" + traceback.format_exc(limit=2))

    def abilities(self): self.reload(); return self.good

    def do(self, line):
        name, _, value = line.partition(":"); name = name.strip()
        if name not in self.abilities(): print(f"[do] no such ability: {name!r}"); return False
        try: self.good[name][1](self.robot, value.strip()); print(f"[do] {line}"); return True
        except Exception: print(f"[do] {name} failed:\n" + traceback.format_exc(limit=2)); return False

    def keep(self, name, data):
        """A copy for the film edit. A problem here must never stop Otto."""
        try:
            d = old.LOG_DIR / f"{time.strftime('%Y-%m-%d')}_film"; d.mkdir(parents=True, exist_ok=True); f = d / f"{time.strftime('%H%M%S')}_{name}"
            if name.endswith(".wav"):
                with wave.open(str(f), "wb") as w: w.setnchannels(1); w.setsampwidth(2); w.setframerate(RATE); w.writeframes(data)
            else: f.write_bytes(data)
        except Exception as e: print(f"[keep] {e}")

    def log(self, row):
        try:
            old.LOG_DIR.mkdir(exist_ok=True); now = time.time()
            row = {"at": time.strftime("%H:%M:%S", time.localtime(now)) + f".{int(now % 1 * 1000):03d}", **row}
            with open(old.LOG_DIR / f"{time.strftime('%Y-%m-%d')}_live.jsonl", "a", encoding="utf-8") as f: f.write(json.dumps(row, ensure_ascii=False) + "\n")
        except Exception as e: print(f"[log] {e}")

    def respond(self, heard, source):
        """Words in -> what he says. Also files the wish and uses the abilities."""
        t = time.time(); d = self.mind.think(heard); done = [x for x in d["do"] if self.do(x)]
        if d["ask_programmer"]:
            with open(LIVE / "requests.jsonl", "a", encoding="utf-8") as f:
                f.write(json.dumps({"at": time.strftime("%H:%M:%S"), "wish": d["ask_programmer"], "heard": heard, "otto_said": d["say"]}, ensure_ascii=False) + "\n")
            print(f"[WISH] {d['ask_programmer']}")
        print(f"[{source}] heard: {heard!r}\n        said:  {d['say']!r}  ({time.time() - t:.1f} s)")
        self.log({"source": source, "heard": heard, "said": d["say"], "did": done, "wish": d["ask_programmer"], "think_s": round(time.time() - t, 2)}); return d

    def say(self, text):
        s = self.voice.speak(text); self.keep("otto.wav", s); return s

    def talk(self, pcm, by_voice=False, heard=None):
        self.keep("boss.wav", pcm)
        heard = self.ears.hear(pcm) if heard is None else heard
        if len(heard) < 2 and by_voice:                     # the robot started listening on a noise: no words, stay quiet
            self.log({"source": "noise", "sound_s": round(len(pcm) / 2 / RATE, 2)}); return heard, "", None
        if len(heard) < 2:
            said = old.NOT_UNDERSTOOD[self.miss % 3]; self.miss += 1; self.log({"source": "talk", "heard": "", "said": said, "sound_s": round(len(pcm) / 2 / RATE, 2)})
            return heard, said, self.say(said)
        d = self.respond(heard, "talk"); return heard, d["say"], self.say(d["say"])

    def firmware(self):
        b = LIVE / "firmware" / "build.txt"; f = LIVE / "firmware" / "firmware.bin"
        try: return (int(b.read_text().strip()), f) if f.exists() else (0, f)
        except (OSError, ValueError): return 0, f

    def may_think(self):
        d = time.strftime("%Y-%m-%d")
        if d != self.day: self.day, self.count = d, 0
        self.count += 1; return self.count <= self.limit


def make_handler(L):
    class H(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        def log_message(self, *a): pass

        def out(self, code, body=b"", ctype="text/plain; charset=utf-8", headers=None):
            body = body.encode("utf-8") if isinstance(body, str) else body
            self.send_response(code); self.send_header("Content-Type", ctype); self.send_header("Content-Length", str(len(body))); self.send_header("Connection", "close")
            for k, v in (headers or {}).items(): self.send_header(k, v)
            self.end_headers()
            try: self.wfile.write(body)
            except (ConnectionError, OSError): print("[http] the robot hung up early")

        def robot_ok(self): return not L.token or self.headers.get("X-Otto-Token", "") == L.token
        def here(self): return self.client_address[0] in ("127.0.0.1", "::1") and not self.headers.get("Origin")

        def do_GET(self):
            u = urllib.parse.urlparse(self.path); q = {k: v[0] for k, v in urllib.parse.parse_qs(u.query).items()}
            num = lambda k: int(q[k]) if q.get(k, "").lstrip("-").isdigit() else 0
            if u.path == "/ping": return self.out(200, "otto-brain ok")
            if u.path == "/state" and self.here():
                return self.out(200, json.dumps({"told": L.robot.next_text(L.firmware()[0]).split("\n"), "voice": L.robot.voice_now, "abilities": {k: v[0] for k, v in L.abilities().items()},
                                                 "robot_asked_s_ago": round(time.time() - L.last_seen, 1) if L.last_seen else None, "robot_program": L.robot_build, "robot_up_s": getattr(L, "robot_up", None), "robot_boot": getattr(L, "robot_boot", None), "robot_rssi": getattr(L, "robot_rssi", None), "answers_today": L.count}, ensure_ascii=False, indent=1))
            if not self.robot_ok(): return self.out(401, "wrong token")
            if u.path == "/next":
                L.last_seen = time.time(); b = num("build")
                if b != L.robot_build: L.robot_build = b; print(f"[robot] here, program {b}")
                up, boot = num("up"), num("boot"); L.robot_rssi = num("rssi")      # build 14+: why he restarted, signal
                if up and up < getattr(L, "robot_up", 0):                          # he restarted since the last time
                    why = {1: "power on", 3: "software", 4: "crash", 5: "watchdog", 6: "watchdog", 7: "watchdog", 9: "BROWNOUT (battery too weak)", 11: "USB"}.get(boot, str(boot))
                    print(f"[robot] RESTARTED: {why}"); L.log({"source": "robot_restart", "why": why, "rssi": L.robot_rssi})
                L.robot_up = up or 0; L.robot_boot = boot
                L.reload(); return self.out(200, L.robot.next_text(L.firmware()[0], robot=True))
            if u.path == "/sound": s = L.robot.sounds.get(num("id")); return self.out(200, s, "application/octet-stream") if s else self.out(404)
            if u.path == "/picture": s = L.robot.pics.get(num("id")); return self.out(200, s, "application/octet-stream") if s else self.out(404)
            if u.path == "/firmware":
                b, f = L.firmware()
                if not b or b != num("build"): return self.out(404)
                data = f.read_bytes(); print(f"[robot] fetches program {b} ({len(data) // 1024} kB)"); return self.out(200, data, "application/octet-stream", {"X-MD5": hashlib.md5(data).hexdigest()})
            self.out(404, "not found")

        def do_POST(self):
            u = urllib.parse.urlparse(self.path); n = int(self.headers.get("Content-Length", "0") or 0)
            if n <= 0 or n > RATE * 2 * 15: return self.out(400, "bad length")
            data = self.rfile.read(n)
            if u.path == "/talk":
                if not self.robot_ok(): return self.out(401, "wrong token")
                if n % 2: return self.out(400, "bad sound length")
            elif not (u.path in ("/text", "/tell", "/do") and self.here()): return self.out(404, "not found")
            if u.path == "/do": return self.out(200 if L.do(data.decode("utf-8")) else 400, "")
            words_heard = None
            if not L.may_think(): return self.out(429, "daily limit reached")
            if not L.busy.acquire(timeout=20): return self.out(503, "busy")
            try:
                if u.path == "/talk":
                    _, _, sound = L.talk(data, "voice=1" in u.query, words_heard)
                    return self.out(204, "") if sound is None else self.out(200, sound, "application/octet-stream")
                words = data.decode("utf-8").strip(); d = L.respond(f"[{words}]" if u.path == "/tell" else words, u.path[1:])
                if u.path == "/tell" or "speak=1" in u.query: L.robot.add_sound(L.say(d["say"]))
                return self.out(200, json.dumps(d, ensure_ascii=False))
            except Exception: print("[http] error:\n" + traceback.format_exc(limit=3)); return self.out(500, "brain error")
            finally: L.busy.release()
    return H


def fresh():
    keep = LIVE / "old" / time.strftime("%Y-%m-%d_%H%M%S"); keep.mkdir(parents=True)
    for n in ("look.json", "voice.json", "abilities.py", "character.md", "requests.jsonl"):
        if (LIVE / n).exists(): shutil.copy2(LIVE / n, keep / n)
    shutil.copy(LIVE / "look_start.json", LIVE / "look.json"); shutil.copy(LIVE / "voice_start.json", LIVE / "voice.json")
    if (LIVE / "abilities_start.py").exists(): shutil.copy(LIVE / "abilities_start.py", LIVE / "abilities.py")
    if (LIVE / "requests.jsonl").exists(): (LIVE / "requests.jsonl").unlink()
    print(f"[fresh] back to the start of the film; the last state is kept in {keep}")


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("--no-llm", action="store_true"); ap.add_argument("--fresh", action="store_true"); ap.add_argument("--host", default="0.0.0.0"); ap.add_argument("--port", type=int, default=old.PORT); a = ap.parse_args()
    old.load_env()
    if a.fresh: fresh()
    L = Live(not a.no_llm)
    if not L.token: print("[warn] OTTO_TOKEN is not set")
    s = ThreadingHTTPServer((a.host, a.port), make_handler(L)); print(f"[live] ready on port {a.port}", flush=True)
    try: s.serve_forever()
    except KeyboardInterrupt: print("[live] stopped")


if __name__ == "__main__": main()
