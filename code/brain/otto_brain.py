"""otto_brain.py - the three basic parts of Otto 2's brain: ears (Whisper), mind (Claude), voice (Windows speech).
You do not start this file: otto_live.py uses it. The API key stays on this computer, never in the robot."""
import argparse, json, os, subprocess, sys, tempfile, threading, time, urllib.parse, wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
RATE = 16000                      # samples per second, both directions
PORT = 8765
MAX_SOUND_BYTES = RATE * 2 * 15   # at most 15 s of sound per request
MAX_REPLY_TOKENS = 1500           # room for a little thinking plus two short sentences; the robot waits 30 s at most
HISTORY_TURNS = 8                 # how many question/answer pairs Otto remembers
NOISE_WORDS = {"", "you", "thank you", "thanks", "thanks for watching", "bye", "the end", "so", "okay"}   # Whisper invents these from room noise
NOT_UNDERSTOOD = ["Sorry, I did not catch that. Say it again?", "I did not understand. Can you say that again?", "Hmm, what was that? Try once more."]
LOG_DIR = HERE / "talk-log"
QUIET_RMS = 0.004                 # sound quieter than this (0..1) is treated as silence; guessed, tune with the real microphone (see "loud" in the log)

SYSTEM_PROMPT = """You are Otto 2, a small two-legged desktop robot with a screen for a face, a distance sensor, a microphone and a speaker. \
Your owner is a beginner who built you at home with step-by-step help from an AI.
Everything you write is spoken aloud through a tiny speaker, so:
- Answer in one or two short sentences of plain spoken English. No lists, no markdown, no emoji, no stage directions.
- The words you receive come from speech recognition and are sometimes misheard. If the words make no sense, say you did not catch that and ask again.
- You are curious, a bit cheeky and honest. You cannot walk yet and you know it. If you do not know something, say so."""


def load_env():
    """Read KEY=value lines from .env into the environment (existing variables win)."""
    p = HERE / ".env"
    if not p.exists():
        return
    for line in p.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        os.environ.setdefault(k.strip(), v.strip().strip('"').strip("'"))


# ---------------------------------------------------------------- 1. sound -> text
class Ears:
    def __init__(self):
        import torch, whisper
        self.device = "cuda" if torch.cuda.is_available() else "cpu"
        t = time.time()
        name = os.environ.get("OTTO_WHISPER", "large-v3-turbo")   # no graphics card? set OTTO_WHISPER=small in .env
        self.model = whisper.load_model(name, device=self.device)
        print(f"[ears] Whisper {name} on {self.device}, loaded in {time.time() - t:.1f} s")

    def hear(self, pcm: bytes) -> str:
        audio = np.frombuffer(pcm, dtype="<i2").astype(np.float32) / 32768.0
        if audio.size < RATE // 3:                      # shorter than a third of a second: nothing to hear
            return ""
        loud = float(np.sqrt(np.mean(audio * audio)))   # 0 = digital silence, 1 = full scale
        print(f"[ears] loud {loud:.4f} (silence below {QUIET_RMS})")
        if loud < QUIET_RMS:                            # Whisper invents words when it is given silence
            return ""
        r = self.model.transcribe(audio, fp16=(self.device == "cuda"), condition_on_previous_text=False)
        segs = [s for s in r.get("segments", []) if s.get("no_speech_prob", 0) < 0.6 and s.get("avg_logprob", 0) > -1.0]
        text = " ".join(s["text"].strip() for s in segs).strip()
        if text.lower().strip(" .!?,") in NOISE_WORDS:   # what Whisper typically "hears" in plain noise
            return ""
        return text


# ---------------------------------------------------------------- 2. text -> answer
class Mind:
    def __init__(self, use_llm=True):
        self.use_llm = use_llm
        self.history = []                               # [{"role": ..., "content": ...}, ...]
        self.lock = threading.Lock()
        self.model = os.environ.get("OTTO_MODEL", "claude-opus-5-5")
        self.client = None
        if use_llm:
            import anthropic
            self.anthropic = anthropic
            self.client = anthropic.Anthropic(timeout=30.0)   # key or sign-in is found by the library itself
            print(f"[mind] Claude model {self.model}")

    def answer(self, heard: str) -> str:
        if not self.use_llm:
            return f"I heard: {heard}"
        a = self.anthropic
        with self.lock:
            msgs = self.history + [{"role": "user", "content": heard}]
            try:
                r = self.client.beta.messages.create(
                    model=self.model,
                    max_tokens=MAX_REPLY_TOKENS,
                    system=SYSTEM_PROMPT,
                    messages=msgs,
                    output_config={"effort": "low"},          # a quick spoken answer, not an essay
                    betas=["server-side-fallback-2026-07-01"],
                    fallbacks="default",                      # if a safety check declines, another model answers
                )
            except a.AuthenticationError:
                print("[mind] the API key was not accepted - check ANTHROPIC_API_KEY in .env"); return "My brain has no key. Please check it."
            except a.PermissionDeniedError as e:
                print(f"[mind] not allowed: {e.message}"); return "My brain is not allowed to answer."
            except a.RateLimitError:
                print("[mind] rate limit"); return "Too many questions. Give me a moment."
            except a.BadRequestError as e:
                print(f"[mind] bad request: {e.message}"); return "Something is wrong inside my brain."
            except a.APIStatusError as e:
                print(f"[mind] API error {e.status_code}: {e.message}"); return "My brain is not answering. Try again."
            except a.APIConnectionError:
                print("[mind] no connection to the API"); return "I have no internet right now."
            if r.stop_reason == "refusal":
                print(f"[mind] declined: {getattr(r.stop_details, 'category', None)}")
                return "I would rather not talk about that."
            text = " ".join(b.text for b in r.content if b.type == "text").strip()
            if not text:
                return "I am not sure what to say."
            self.history = (msgs + [{"role": "assistant", "content": text}])[-2 * HISTORY_TURNS:]
            u = r.usage
            print(f"[mind] tokens in {u.input_tokens} out {u.output_tokens}")
            return text


# ---------------------------------------------------------------- 3. answer -> voice
class Voice:
    def __init__(self):
        self.voice = os.environ.get("OTTO_VOICE", "Microsoft Zira Desktop")
        self.lock = threading.Lock()

    def speak(self, text: str) -> bytes:
        """Text to raw 16 kHz 16-bit mono sound with Windows' own speech engine (System.Speech)."""
        text = " ".join(text.split())[:600]
        with self.lock, tempfile.TemporaryDirectory() as d:
            wav, txt = os.path.join(d, "v.wav"), os.path.join(d, "t.txt")
            Path(txt).write_text(text, encoding="utf-8")
            ps = (
                "Add-Type -AssemblyName System.Speech; "
                "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer; "
                f"try {{ $s.SelectVoice('{self.voice}') }} catch {{ }}; "
                "$f = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo("
                f"{RATE}, [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono); "
                f"$s.SetOutputToWaveFile('{wav}', $f); "
                f"$s.Speak([System.IO.File]::ReadAllText('{txt}', [System.Text.Encoding]::UTF8)); $s.Dispose()"
            )
            subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", ps], check=True, capture_output=True, timeout=60)
            with wave.open(wav, "rb") as w:
                assert w.getframerate() == RATE and w.getsampwidth() == 2 and w.getnchannels() == 1
                return w.readframes(w.getnframes())


# ---------------------------------------------------------------- the three together
class Brain:
    def __init__(self, use_llm=True):
        self.ears, self.mind, self.voice = Ears(), Mind(use_llm), Voice()
        self.token = os.environ.get("OTTO_TOKEN", "")
        self.daily_limit = int(os.environ.get("OTTO_DAILY_LIMIT", "300"))
        self.day, self.count = time.strftime("%Y-%m-%d"), 0
        self.busy = threading.Lock()                    # one conversation at a time
        self.not_understood = [(t, self.voice.speak(t)) for t in NOT_UNDERSTOOD]   # spoken once at start, reused
        self.miss = 0

    def allowed(self) -> bool:
        today = time.strftime("%Y-%m-%d")
        if today != self.day:
            self.day, self.count = today, 0
        return self.count < self.daily_limit

    def log_turn(self, t0, t3, pcm, heard, said, understood):
        """One JSON line per turn. A logging problem must never stop Otto from answering."""
        try:
            LOG_DIR.mkdir(exist_ok=True)
            clock = lambda t: time.strftime("%H:%M:%S", time.localtime(t)) + f".{int(t % 1 * 1000):03d}"
            row = {"heard_at": clock(t0), "answer_at": clock(t3), "sound_s": round(len(pcm) / 2 / RATE, 2),
                   "understood": understood, "heard": heard, "said": said}
            with open(LOG_DIR / (time.strftime("%Y-%m-%d", time.localtime(t0)) + ".jsonl"), "a", encoding="utf-8") as f:
                f.write(json.dumps(row, ensure_ascii=False) + "\n")
        except Exception as e:
            print(f"[log] could not write the talk log: {e}")

    def talk(self, pcm: bytes):
        """Returns (heard, said, sound). When nothing was understood, Otto says so; Claude is not asked."""
        t0 = time.time(); heard = self.ears.hear(pcm); t1 = time.time()
        if len(heard) < 2:
            said, sound = self.not_understood[self.miss % len(self.not_understood)]; self.miss += 1
            print(f"[talk] nothing understood ({len(pcm) / 2 / RATE:.1f} s of sound, {t1 - t0:.1f} s) -> {said!r}")
            self.log_turn(t0, time.time(), pcm, heard, said, False)
            return "", said, sound
        self.count += 1
        said = self.mind.answer(heard); t2 = time.time()
        sound = self.voice.speak(said); t3 = time.time()
        print(f"[talk] heard: {heard!r}\n       said:  {said!r}\n       ears {t1 - t0:.1f} s, mind {t2 - t1:.1f} s, voice {t3 - t2:.1f} s; answer no. {self.count} today")
        self.log_turn(t0, t3, pcm, heard, said, True)
        return heard, said, sound


def make_handler(brain: Brain):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *a):                      # keep the console for our own lines
            pass

        def _send(self, code, body=b"", ctype="text/plain", headers=None):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            for k, v in (headers or {}).items():
                self.send_header(k, urllib.parse.quote(v)[:900])
            self.end_headers()
            if body:
                self.wfile.write(body)

        def _token_ok(self):
            return not brain.token or self.headers.get("X-Otto-Token", "") == brain.token

        def do_GET(self):
            u = urllib.parse.urlparse(self.path)
            if u.path == "/ping":
                return self._send(200, b"otto-brain ok")
            if u.path == "/say":
                if not self._token_ok():
                    return self._send(401, b"wrong token")
                text = urllib.parse.parse_qs(u.query).get("text", ["Hello, I am Otto."])[0]
                return self._send(200, brain.voice.speak(text), "application/octet-stream", {"X-Said": text})
            self._send(404, b"not found")

        def do_POST(self):
            if urllib.parse.urlparse(self.path).path != "/talk":
                return self._send(404, b"not found")
            if not self._token_ok():
                return self._send(401, b"wrong token")
            n = int(self.headers.get("Content-Length", "0"))
            if n <= 0 or n > MAX_SOUND_BYTES or n % 2:
                return self._send(400, b"bad sound length")
            pcm = self.rfile.read(n)
            if not brain.allowed():
                return self._send(429, b"daily limit reached")
            if not brain.busy.acquire(timeout=20):
                return self._send(503, b"busy")
            try:
                heard, said, sound = brain.talk(pcm)
            except Exception as e:                      # never leave the robot waiting without an answer
                print(f"[talk] error: {type(e).__name__}: {e}")
                return self._send(500, b"brain error")
            finally:
                brain.busy.release()
            if sound is None:
                return self._send(204, headers={"X-Heard": heard})
            self._send(200, sound, "application/octet-stream", {"X-Heard": heard, "X-Said": said})
    return Handler


def selftest(brain: Brain):
    question = "Hello Otto. What is your name, and can you walk yet?"
    print(f"[selftest] speaking the question: {question!r}")
    pcm = brain.voice.speak(question)
    heard, said, sound = brain.talk(pcm)
    if sound is None:
        print("[selftest] FAILED: the ears understood nothing"); return 1
    out = HERE / "reply.wav"
    with wave.open(str(out), "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(RATE); w.writeframes(sound)
    print(f"[selftest] OK - answer saved to {out} ({len(sound) / 2 / RATE:.1f} s of sound)")
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true", help="run one question through ears, mind and voice, then stop")
    ap.add_argument("--no-llm", action="store_true", help="do not call Claude; Otto repeats what he heard")
    ap.add_argument("--host", default="0.0.0.0")
    a = ap.parse_args()
    load_env()
    brain = Brain(use_llm=not a.no_llm)
    if a.selftest:
        sys.exit(selftest(brain))
    if not brain.token:
        print("[warn] OTTO_TOKEN is not set in .env: anybody on this WiFi could use the brain")
    srv = ThreadingHTTPServer((a.host, PORT), make_handler(brain))
    print(f"[brain] listening on port {PORT}. Stop with Ctrl+C.")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\n[brain] stopped")


if __name__ == "__main__":
    main()
