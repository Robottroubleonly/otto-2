/*
  OTTO 2 - THE ROBOT PROGRAM: he listens, talks, makes faces and walks.
  He does nothing alone: the computer program (brain/otto_live.py) thinks for him. Almost everything can be changed WHILE HE RUNS:
    - about once a second he asks the computer (brain/otto_live.py) "anything new?" and gets a short list of settings:
      which way the picture is turned, eye colour, eyelids, volume, a tune, a picture for his whole face, words to say;
    - when the program itself changes, he fetches the new program over WiFi and restarts (no cable).
  Until the computer answers, the eyes lie sideways. The computer then sends the right turn (brain/live/look.json, "turn").

  Board: ESP32-S3-Zero (ESP32-S3FH4R2). Arduino IDE: "ESP32S3 Dev Module", USB CDC On Boot: Enabled,
  Flash Size: 4MB, PSRAM: QSPI PSRAM, Partition Scheme: Default 4MB with spiffs (it has TWO program places, needed for
  the update over WiFi), esp32 core 3.3.11. Library: VL53L0X by Pololu 1.3.1.

  Wiring:
    Screen ST7789 240x240:  SCL 12, SDA 11, CS 10, DC 9 (VCC, BL, RST on 3V3)
    Amplifier MAX98357A:    BCLK 13, LRC 7, DIN 8
    Microphone INMP441:     SCK 13, WS 7, SD 6, L/R to GND (shares BCLK and WS with the amplifier)
    Distance sensor VL53L0X: SCL 4, SDA 5
    Motors (GPIO 1, 2, 43, 44): held LOW (relaxed) except during a short order from the computer (build 6: walk/back/center, max 6 steps).

  Power: battery switch or lab supply 3.70 V, OR the rear USB cable while programming - never both.
  WiFi name, password, the computer's address and the shared word are in wifi_settings.h. 2.4 GHz only.

  How to use:
    1. Start otto_live.py on the computer. 2. Switch Otto on: one beep, then two quick beeps = WiFi found. Red square at the top = no WiFi, yellow = the computer does not answer, no square = all good.
    3. Hand 5-15 cm in front of his face: the bar turns GREEN, speak (up to 12 s). Take the hand away: BLUE = thinking,
       WHITE = speaking. RED = the computer did not answer. A YELLOW bar that grows = he is being reprogrammed: do not switch off.
    Serial Monitor (115200): 't' records 4 s without the hand, 'p' asks the computer "are you there", 'r' turns the picture.

  Update safety: the new program must arrive whole (MD5 sum checked), needs the shared word, and counts as good only after it
  has joined WiFi and talked to the computer. If it never manages that, the next power-off/on brings the old program back.
*/
#include <SPI.h>
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Update.h>
#include <Preferences.h>
#include <ESP_I2S.h>
#include <VL53L0X.h>
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "wifi_settings.h"   // WIFI_SSID, WIFI_PASS, BRAIN_HOST, BRAIN_PORT, OTTO_TOKEN

float noiseFloor = 40;                     // the room's own microphone level, learned while nobody speaks
const int FW_BUILD = 20;                  // raise by 1 for every program that is sent over WiFi

// ---------- pins ----------
const int TFT_SCK = 12, TFT_MOSI = 11, TFT_CS = 10, TFT_DC = 9;
const int I2S_BCLK = 13, I2S_WS = 7, I2S_DOUT = 8, I2S_DIN = 6;
const int TOF_SCL = 4, TOF_SDA = 5;
const int SERVO_PIN[4] = {1, 2, 43, 44};   // not moved here, only held LOW

// ---------- numbers with names ----------
const int SAMPLE_RATE = 16000;            // samples per second
const int MAX_RECORD_S = 12;              // longest question, seconds
const int MIN_RECORD_MS = 400;            // shorter than this is not sent
// Listening by voice, no hand needed. Level = 0..100 from readMic(), 1 point = 0.6 dB.
const int VOICE_MARGIN = 20;              // this many points above the room's own noise = someone speaks (12 dB; build 12: 28 made him deaf, the room noise is handled by the floor instead)
const int VOICE_START_MS = 250;           // loud this long before he starts listening (a knock or click is shorter)
const int VOICE_END_QUIET_MS = 900;       // this long quiet = the sentence is over
const int VOICE_MIN_SPEECH_MS = 350;      // less real speech than this is not sent
const int VOICE_AFTER_SPEAK_MS = 1500;    // after he speaks he does not listen this long (he must not hear himself)
const int PRE_BLOCKS = 20;                // ~0.3 s kept from before the start, so the first word is not cut
const int MIC_GAIN_SHIFT = 13;            // 32-bit sample >> 13 = 16-bit sample made 8x louder (the microphone is quiet; guessed, tune with 't')
const int HAND_NEAR_MM = 150;             // hand closer than this = "listen"
const int HAND_AWAY_MM = 220;             // hand farther than this = "stop listening" (gap avoids flicker)
const int HAND_HOLD_MS = 250;             // the hand must stay near this long before he listens
const int HTTP_TIMEOUT_MS = 45000;        // the computer may need a while to think
const int MAX_PLAY_S = 40;                // never play longer than this
const int WIFI_TRY_MS = 15000;            // one attempt to join the WiFi
const int ASK_EVERY_MS = 900;             // how often he asks the computer "anything new?" while nobody talks
const int ASK_AGAIN_AFTER_FAIL_MS = 1500; // the computer did not answer: try again this soon (6000 made the first minute after a start feel dead)
const int ASK_CONNECT_MS = 1500;          // the first packets after joining WiFi can be slow; 400 failed again and again after a start
const float VOLUME_MAX = 0.8f;            // louder draws too much current together with WiFi (0.5 was used on 12-19)

// ---------- screen (ST7789, no library) ----------
SPIClass spiTft(FSPI);
SPISettings tftSpi(27000000, MSBFIRST, SPI_MODE0);
const uint16_t BLACK = 0x0000, WHITE = 0xFFFF, RED = 0xF800, GREEN = 0x07E0, BLUE = 0x001F, YELLOW = 0xFFE0;

// Which way is up. The screen sits in the head with its pin row at the side, so the picture has to be turned.
// 0 = pin row at the top, 1 = on the left, 2 = at the bottom, 3 = on the right (seen from the front).
// 3 is right for this head (eyes side by side, the small WiFi square top left).
const int SCREEN_TURN_AT_START = 0;                           // 0 = eyes lie sideways, ON PURPOSE (the film starts here); the computer sends 3 when he is "fixed"
int screenTurn = SCREEN_TURN_AT_START;
const uint8_t TURN_MADCTL[4] = {0x00, 0x60, 0xC0, 0xA0};      // what the screen chip is told for each turn
const int TURN_X0[4] = {0, 0, 0, 80};                         // the chip has 320 rows, the glass shows 240 of them:
const int TURN_Y0[4] = {0, 0, 80, 0};                         // two of the turns start 80 further in

void tftCommand(uint8_t c) { digitalWrite(TFT_DC, LOW); digitalWrite(TFT_CS, LOW); spiTft.transfer(c); digitalWrite(TFT_CS, HIGH); }
void tftData(const uint8_t *d, int n) { digitalWrite(TFT_DC, HIGH); digitalWrite(TFT_CS, LOW); spiTft.writeBytes(d, n); digitalWrite(TFT_CS, HIGH); }
void tftWindow(int x0, int y0, int x1, int y1) {
  x0 += TURN_X0[screenTurn]; x1 += TURN_X0[screenTurn]; y0 += TURN_Y0[screenTurn]; y1 += TURN_Y0[screenTurn];
  uint8_t ca[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t ra[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  tftCommand(0x2A); tftData(ca, 4); tftCommand(0x2B); tftData(ra, 4); tftCommand(0x2C);
}
void tftRect(int x, int y, int w, int h, uint16_t color) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > 240) w = 240 - x;
  if (y + h > 240) h = 240 - y;
  if (w <= 0 || h <= 0) return;
  static uint8_t line[240 * 2];
  for (int i = 0; i < w; i++) { line[2 * i] = color >> 8; line[2 * i + 1] = color & 0xFF; }
  spiTft.beginTransaction(tftSpi);
  tftWindow(x, y, x + w - 1, y + h - 1);
  digitalWrite(TFT_DC, HIGH); digitalWrite(TFT_CS, LOW);
  for (int r = 0; r < h; r++) spiTft.writeBytes(line, w * 2);
  digitalWrite(TFT_CS, HIGH);
  spiTft.endTransaction();
}
void tftBegin() {
  pinMode(TFT_CS, OUTPUT); pinMode(TFT_DC, OUTPUT); digitalWrite(TFT_CS, HIGH);
  spiTft.begin(TFT_SCK, -1, TFT_MOSI, TFT_CS);
  spiTft.beginTransaction(tftSpi);
  tftCommand(0x01); delay(150);
  tftCommand(0x11); delay(120);
  uint8_t fmt = 0x55; tftCommand(0x3A); tftData(&fmt, 1);
  uint8_t dir = TURN_MADCTL[screenTurn]; tftCommand(0x36); tftData(&dir, 1);
  tftCommand(0x21); tftCommand(0x13); tftCommand(0x29); delay(20);
  spiTft.endTransaction();
}
void tftTurn() {                                              // tell the screen chip again which way is up
  uint8_t dir = TURN_MADCTL[screenTurn];
  spiTft.beginTransaction(tftSpi); tftCommand(0x36); tftData(&dir, 1); spiTft.endTransaction();
}

// ---------- face ----------
// Everything about the look that can be changed from the computer while he runs.
struct Look {
  uint16_t eye = 0xFFFF, pupil = 0x0000, back = 0x0000;       // colours, RGB565
  int r = 42, dx = 48, y = 100;                               // eye radius, half the distance between the eyes, height on the screen
  int lidTop = 0, lidLow = 0;                                 // how much of the eye the lids cover, percent
  int slant = 0;                                              // -20..20: + = angry (inner corners down), - = sad
  int px = 0, py = 0;                                         // where he looks, pixels
  int size = 0;                                               // pupil radius; 0 = follows the distance of the hand
  bool blink = false;
  float volume = 0.5f;
} look;
int pupilNow = 18;                                            // pupil radius from the distance sensor, 12..34
long picSeen = 0;                                             // the last picture already shown
bool pictureOn = false;                                       // a picture from the computer covers the face
bool faceDirty = true;

// Draws both eyes line by line from the settings. closed = 0..100 percent extra lid (for blinking).
void drawFace(int closed = 0) {
  static uint8_t line[240 * 2];
  int r = look.r, p = min(look.size > 0 ? look.size : pupilNow * r / 42, r * 85 / 100);   // the pupil never fills the whole eye
  int y0 = max(0, look.y - 62), y1 = min(189, look.y + 62);   // always the same area, so a smaller eye wipes a bigger one
  int top = max(look.lidTop, closed), low = look.lidLow;
  spiTft.beginTransaction(tftSpi);
  tftWindow(0, y0, 239, y1);
  digitalWrite(TFT_DC, HIGH); digitalWrite(TFT_CS, LOW);
  for (int y = y0; y <= y1; y++) {
    int dy = y - look.y;
    for (int x = 0; x < 240; x++) {
      bool left = x < 120; int dx = x - (left ? 120 - look.dx : 120 + look.dx);
      uint16_t c = look.back;
      if (dx * dx + dy * dy <= r * r) {
        int inner = left ? dx : -dx;                          // grows towards the nose
        int lidY = -r + 2 * r * top / 100 + look.slant * inner / r;
        if ((top == 0 && look.slant == 0) || dy >= lidY) {
          if (dy <= r - 2 * r * low / 100) {
            int ex = dx - look.px, ey = dy - 4 - look.py;
            c = top >= 100 ? look.back : (ex * ex + ey * ey <= p * p) ? look.pupil : look.eye;
          }
        }
      }
      line[2 * x] = c >> 8; line[2 * x + 1] = c & 0xFF;
    }
    spiTft.writeBytes(line, sizeof(line));
  }
  digitalWrite(TFT_CS, HIGH);
  spiTft.endTransaction();
}
void drawBar(uint16_t color, int widthPct) {                  // the bar under the eyes: colour = what he is doing
  int w = constrain(widthPct, 0, 100) * 2;
  tftRect(20, 176, 200, 52, pictureOn ? BLACK : look.back);     // also wipes the grin below
  tftRect(120 - w / 2, 196, w, 20, color);
}
// The speaking mouth: a confident grin that opens with the voice; the right corner sits a bit higher.
void drawMouth(int pct) {
  tftRect(20, 176, 200, 52, pictureOn ? BLACK : look.back);
  int open = pct * 24 / 100;
  for (int x = -66; x <= 66; x += 2) {
    float u = x / 66.0f;
    int top = 184 + (int)(12 * (1 - u * u)) - (int)(4 * u);   // corners up = smile
    int h = 3 + (int)(open * (1 - u * u));                     // opens most in the middle
    tftRect(120 + x, top, 2, h, WHITE);
  }
}
void drawWifiDot(bool wifi, bool computer = true) { tftRect(113, 8, 14, 14, !wifi ? RED : computer ? (pictureOn ? BLACK : look.back) : YELLOW); }   // build 19: top middle (the round screen hides corners); all good = no dot   // yellow = WiFi works, the computer does not answer
// Golden spiky hair along the top edge, shown while the eyes are golden (#FFE45C = 0xFF2B).
const uint16_t GOLD_EYE = 0xFF2B, GOLD_HAIR = 0xFE83;
void drawSpikes() {
  for (int i = 0; i < 6; i++) {
    int cx = 20 + i * 40, h = (i % 2) ? 36 : 26;               // tall and short spikes in turn
    for (int y = 0; y < h; y++) {                               // a triangle: wide at y = 36, pointed at the top
      int half = 22 * (y + 36 - h) / 36; if (half < 1) continue;
      tftRect(cx - half, 36 - h + y, 2 * half, 1, GOLD_HAIR);
    }
  }
}
void redrawAll(bool wifiOk) {
  tftRect(0, 0, 240, 240, look.back); drawFace();
  if (look.eye == GOLD_EYE) drawSpikes();
  drawWifiDot(wifiOk); faceDirty = false;
}

// ---------- sound ----------
I2SClass i2s;
bool soundOk = false;
void beep(int hz, int ms, float volume = 0.2f) {
  if (!soundOk) return;
  const int N = 256; static int32_t buf[N * 2];
  int total = SAMPLE_RATE * ms / 1000; static float phase = 0;
  for (int i = 0; i < total; i += N) {
    for (int k = 0; k < N; k++) {
      float env = 1.0f; int idx = i + k;
      if (idx < 300) env = idx / 300.0f;
      if (total - idx < 300) env = max(0, total - idx) / 300.0f;
      int32_t s = (int32_t)(sinf(phase) * volume * env * 2147483647.0f);
      phase += 2 * PI * hz / SAMPLE_RATE; if (phase > 2 * PI) phase -= 2 * PI;
      buf[2 * k] = s; buf[2 * k + 1] = s;
    }
    i2s.write((uint8_t *)buf, sizeof(buf));
  }
}

// Reads one block from the microphone into 16-bit samples. Returns how many samples, and the loudness 0..100.
const int MIC_BLOCK = 256;
int readMic(int16_t *out, int *level) {
  static int32_t raw[MIC_BLOCK * 2];
  static float dc = 0;                                        // slow average, removes the microphone's offset
  size_t n = i2s.readBytes((char *)raw, sizeof(raw));
  int cnt = n / 8;
  double sum = 0;
  for (int i = 0; i < cnt; i++) {
    float v = (float)(raw[2 * i] >> MIC_GAIN_SHIFT);          // left channel only (L/R pin on GND)
    dc += (v - dc) * 0.002f;
    v -= dc;
    out[i] = (int16_t)constrain((long)v, -32768L, 32767L);
    sum += (double)v * v;
  }
  if (level) {
    double rms = cnt ? sqrt(sum / cnt) : 0;
    double dbfs = 20.0 * log10((rms + 1) / 32768.0);          // 0 dB = full scale
    *level = constrain((int)((dbfs + 70.0) * 100.0 / 60.0), 0, 100);   // -70 dB -> 0, -10 dB -> 100
  }
  return cnt;
}

// ---------- distance sensor ----------
VL53L0X tof;
bool tofOk = false;
int handMm() {                                               // -1 = nothing seen or no answer
  if (!tofOk) return -1;
  int mm = tof.readRangeContinuousMillimeters();
  if (tof.timeoutOccurred() || mm >= 8000) return -1;
  return mm;
}

// ---------- WiFi ----------
bool wifiUp() { return WiFi.status() == WL_CONNECTED; }
wifi_power_t wifiPower = WIFI_POWER_15dBm;                   // build 19: low peaks first (battery); every rejoin switches 15 <-> 19.5 dBm
// Fast join: the first time he joins normally (scan + DHCP) and
// remembers the router's channel, its address (BSSID) and the addresses it gave him. Next time he goes straight to that
// router on that channel with those addresses (no scan, no DHCP) - usually under 1 s. If that fails in 3 s: the normal way.
bool wifiJoin() {
  if (strlen(WIFI_SSID) == 0) { Serial.println("WiFi name is empty in wifi_settings.h"); return false; }
  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setSleep(false);                                       // answers come faster with WiFi sleep off
  unsigned long t0 = millis();
  Preferences m; m.begin("wifi", true);
  uint8_t bssid[6]; int ch = m.getInt("ch", 0); bool fast = false; (void)ch; (void)bssid;   // build 18: fast join OFF - every fast join today ended "joined" with nothing getting through; the normal join takes ~1.1 s here and works
  uint32_t ip = m.getUInt("ip", 0), gw = m.getUInt("gw", 0), mask = m.getUInt("mask", 0);
  m.end();
  if (fast) {
    // build 17: no fixed address any more - the router (Telia) passed nothing for a client that skipped DHCP once the old lease ran out;
    // the known channel and router still make the join fast (DHCP adds ~1 s)
    WiFi.begin(WIFI_SSID, WIFI_PASS, ch, bssid); WiFi.setTxPower(wifiPower);
    while (!wifiUp() && millis() - t0 < 3000) delay(20);
    if (!wifiUp()) {                                          // the router moved or changed: forget it, join the normal way
      Serial.println("WiFi fast join failed, normal join"); WiFi.disconnect(); delay(50);
      WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE); fast = false;
    }
  }
  if (!fast) {
    WiFi.begin(WIFI_SSID, WIFI_PASS); WiFi.setTxPower(wifiPower);   // build 15: full power again (build 14 had 15 dBm: the signal at the table is weak)
    while (!wifiUp() && millis() - t0 < (unsigned long)WIFI_TRY_MS) delay(50);
  }
  if (wifiUp()) {
    Serial.printf("WiFi joined in %lu ms (%s), my address %s, signal %d dBm\n", millis() - t0, fast ? "fast" : "normal",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
    Preferences w; w.begin("wifi", false);                    // remember for the next start
    w.putInt("ch", WiFi.channel()); w.putBytes("bssid", WiFi.BSSID(), 6);
    w.putUInt("ip", (uint32_t)WiFi.localIP()); w.putUInt("gw", (uint32_t)WiFi.gatewayIP()); w.putUInt("mask", (uint32_t)WiFi.subnetMask());
    w.end();
  } else Serial.println("WiFi not joined (wrong name or password, or the network is 5 GHz only).");
  drawWifiDot(wifiUp());
  return wifiUp();
}

// ---------- one question and answer ----------
int16_t *recBuf = nullptr;
size_t recMax = 0;                                            // samples that fit

// Plays sound that is already all in memory (16-bit mono). Used so WiFi hiccups can no longer cut a sentence.
void playMemory(const uint8_t *buf, long bytes) {
  static int32_t out[512 * 2];
  unsigned long lastDraw = 0; long played = 0;
  for (long pos = 0; pos + 1 < bytes; ) {
    int k = 0; long peak = 0;
    for (; k < 512 && pos + 1 < bytes; k++, pos += 2) {
      int16_t v = (int16_t)(buf[pos] | (buf[pos + 1] << 8));
      if (abs(v) > peak) peak = abs(v);
      int32_t w = (int32_t)(v * look.volume) << 16;
      out[2 * k] = w; out[2 * k + 1] = w;
    }
    i2s.write((uint8_t *)out, k * 8); played += k;
    if (millis() - lastDraw > 120) { drawMouth(15 + (int)(peak * 85 / 32768)); lastDraw = millis(); }   // the "mouth"
  }
  Serial.printf("  played %.1f s from memory\n", played / (float)SAMPLE_RATE);
}

void playStream(WiFiClient *s, int remaining) {
  // First choice: fetch the WHOLE answer into PSRAM, then play it without stops.
  if (remaining > 0 && remaining <= MAX_PLAY_S * SAMPLE_RATE * 2) {
    uint8_t *buf = (uint8_t *)ps_malloc(remaining);
    if (buf) {
      long got = 0; unsigned long lastData = millis();
      while (got < remaining && millis() - lastData < 5000) {
        int av = s->available();
        if (av <= 0) { if (!s->connected()) break; delay(2); continue; }
        int n = s->readBytes(buf + got, min((long)av, (long)remaining - got));
        if (n > 0) { got += n; lastData = millis(); }
      }
      playMemory(buf, got);
      free(buf);
      return;
    }
  }
  // Fallback (no PSRAM room or unknown length): play while it arrives, as before.
  static uint8_t in[1024]; static int32_t out[512 * 2];
  uint8_t carry = 0; bool haveCarry = false;
  unsigned long lastData = millis(), t0 = millis(), lastDraw = 0;
  long played = 0;
  while ((remaining > 0 || remaining == -1) && millis() - t0 < (unsigned long)MAX_PLAY_S * 1000UL) {
    int av = s->available();
    if (av <= 0) {
      if (!s->connected() || millis() - lastData > 5000) break;
      delay(2); continue;
    }
    int n = s->readBytes(in, min(av, (int)sizeof(in)));
    if (n <= 0) break;
    lastData = millis(); if (remaining > 0) remaining -= n;
    int i = 0, k = 0; long peak = 0;
    if (haveCarry && n > 0) { int16_t v = (int16_t)(carry | (in[0] << 8)); out[0] = out[1] = (int32_t)(v * look.volume) << 16; k = 1; i = 1; haveCarry = false; }
    for (; i + 1 < n; i += 2, k++) {
      int16_t v = (int16_t)(in[i] | (in[i + 1] << 8));
      if (abs(v) > peak) peak = abs(v);
      int32_t w = (int32_t)(v * look.volume) << 16;
      out[2 * k] = w; out[2 * k + 1] = w;
    }
    if (i < n) { carry = in[i]; haveCarry = true; }
    if (k) { i2s.write((uint8_t *)out, k * 8); played += k; }
    if (millis() - lastDraw > 120) { drawMouth(15 + (int)(peak * 85 / 32768)); lastDraw = millis(); }   // the "mouth"
  }
  Serial.printf("  played %.1f s\n", played / (float)SAMPLE_RATE);
}

unsigned long lastSpokeAt = 0;                                // when his own sound ended
int ask(size_t samples, bool byVoice = false) {
  if (!wifiUp()) { drawBar(RED, 100); beep(220, 300); Serial.println("  no WiFi, not sent"); delay(600); return -1; }
  drawBar(BLUE, 60);
  WiFiClient client; HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(client, BRAIN_HOST, BRAIN_PORT, byVoice ? "/talk?voice=1" : "/talk")) { drawBar(RED, 100); Serial.println("  cannot open the connection"); return -1; }
  http.addHeader("Content-Type", "application/octet-stream");
  http.addHeader("X-Otto-Token", OTTO_TOKEN);
  unsigned long t0 = millis();
  int code = http.POST((uint8_t *)recBuf, samples * 2);
  Serial.printf("  sent %.1f s of sound, answer code %d after %.1f s\n", samples / (float)SAMPLE_RATE, code, (millis() - t0) / 1000.0f);
  if (code == 200) {
    playStream(http.getStreamPtr(), http.getSize());
  } else if (code == 204 && byVoice) {                       // started by a noise, no words in it: stay quiet
    drawBar(look.back, 0);
  } else if (code == 204) {                                   // the computer understood nothing
    drawBar(YELLOW, 40); beep(330, 120); delay(80); beep(262, 160);
  } else {                                                    // no computer, wrong word, daily limit...
    drawBar(RED, 100); beep(220, 300);
    Serial.printf("  problem: %s\n", code < 0 ? http.errorToString(code).c_str() : "the computer refused");
    delay(800);
  }
  http.end();
  lastSpokeAt = millis();
  return code;
}

// Records while keepGoing() says yes (at most MAX_RECORD_S), then asks the computer.
void listenAndAsk(bool (*keepGoing)(unsigned long msSoFar)) {
  if (!recBuf) { drawBar(RED, 100); Serial.println("  no memory for recording"); return; }
  size_t n = 0; int level = 0; unsigned long t0 = millis();
  int16_t block[MIC_BLOCK];
  drawBar(GREEN, 100);
  while (n + MIC_BLOCK <= recMax && keepGoing(millis() - t0)) {
    int got = readMic(block, &level);
    memcpy(recBuf + n, block, got * sizeof(int16_t)); n += got;
    static unsigned long lastDraw = 0;
    if (millis() - lastDraw > 150) { drawBar(GREEN, 30 + level * 70 / 100); lastDraw = millis(); }
  }
  unsigned long ms = millis() - t0;
  Serial.printf("heard %.1f s (%u samples)\n", ms / 1000.0f, (unsigned)n);
  if (ms < (unsigned long)MIN_RECORD_MS) { drawBar(look.back, 0); return; }   // a hand that only passed by
  ask(n);
  drawBar(look.back, 0);
}

bool whileHandNear(unsigned long ms) {
  static unsigned long lastCheck = 0; static int awayCount = 0;
  if (ms < 50) { awayCount = 0; lastCheck = 0; }
  if (ms - lastCheck >= 150) {                                // the sensor has a new reading every ~33 ms; asking 6x a second is enough
    lastCheck = ms;
    int mm = handMm();
    if (mm > 0 && mm < HAND_AWAY_MM) awayCount = 0; else awayCount++;
  }
  return awayCount < 2;                                       // one odd reading does not end the question, two in a row do
}
bool forFourSeconds(unsigned long ms) { return ms < 4000; }

// ---------- "anything new?" - settings, words, pictures and new programs from the computer ----------
long revSeen = -1, saySeen = 0, tuneSeen = 0, moveSeen = 0;    // the last ones already done
bool firstAsk = true;                                         // after a restart: take the settings, skip old words, tunes and pictures

bool openBrain(HTTPClient &http, WiFiClient &client, const String &path, int readMs) {
  http.setConnectTimeout(ASK_CONNECT_MS); http.setTimeout(readMs);
  if (!http.begin(client, BRAIN_HOST, BRAIN_PORT, path)) return false;
  http.addHeader("X-Otto-Token", OTTO_TOKEN);
  return true;
}

// ---------- legs ----------
// Moves come ONLY as a short, bounded order from the computer ("walk:4", "back:2", "center"); nothing repeats on its own.
// Safety: at most 6 steps per order; a hand in front of the face (< 15 cm) stops at once; afterwards the legs go to the
// middle and are released (no signal = relaxed). After a restart old orders are skipped. Motors are switched on one by
// one, 150 ms apart, so the battery protection (~3 A) is not hit by four starting together.
const int SERVO_HZ = 50, SERVO_BITS = 14, PERIOD_US = 20000;   // ESP32-S3: at most 14 bits
const int MAX_STEPS = 15;                                 // build 20 the longest walk in one order
bool servosOn = false;
int trimDeg[4] = {0, 0, 0, 0};                                // build 7: per-motor middle correction from the computer ("trims=a,b,c,d")
void servoAngle(int i, float deg) {                           // 0..180 degrees -> 500..2500 us, 90 = 1500 us = the middle
  deg = constrain(deg + trimDeg[i], 20.0f, 160.0f);           // never to the hard ends
  int us = 500 + (int)(deg * 2000.0f / 180.0f);
  ledcWrite(SERVO_PIN[i], (uint32_t)us * (1UL << SERVO_BITS) / PERIOD_US);
}
bool servosAttach() {
  if (servosOn) return true;
  for (int i = 0; i < 4; i++) {
    if (!ledcAttach(SERVO_PIN[i], SERVO_HZ, SERVO_BITS)) { Serial.printf("LEGS: GPIO %d failed\n", SERVO_PIN[i]); for (int k = 0; k < i; k++) { ledcDetach(SERVO_PIN[k]); pinMode(SERVO_PIN[k], OUTPUT); digitalWrite(SERVO_PIN[k], LOW); } return false; }
    servoAngle(i, 90); delay(150);
  }
  servosOn = true; return true;
}
void servosRelease() {
  if (!servosOn) return;
  for (int i = 0; i < 4; i++) { ledcDetach(SERVO_PIN[i]); pinMode(SERVO_PIN[i], OUTPUT); digitalWrite(SERVO_PIN[i], LOW); }
  servosOn = false;
}
bool handStop() { int mm = handMm(); return mm > 0 && mm < HAND_NEAR_MM; }
// The classic Otto walk: legs swing +-30 degrees, feet tilt +-20 degrees a quarter turn later. dir +1 or -1.
// turn: 0 = straight, -1 = left, +1 = right (build 13: the classic Otto turn - one leg swings a third as far)
bool gait(int steps, int dir, int periodMs, float legA = 30, float footA = 20, int turn = 0) {
  const float A[4] = {turn < 0 ? legA / 3 : legA, turn > 0 ? legA / 3 : legA, footA, footA}, O[4] = {0, 0, 4, -4};
  const float PH[4] = {0, 0, (float)(-dir * PI / 2), (float)(-dir * PI / 2)};
  unsigned long t0 = millis(), total = (unsigned long)steps * periodMs, lastCheck = 0;
  while (millis() - t0 < total) {
    unsigned long el = millis() - t0;
    float ph = 2 * PI * el / periodMs;
    // build 8: swing grows in over the first half step and fades out over the last one - no jump at the start (18:59 he fell right)
    float env = min(1.0f, min(el / (periodMs * 0.5f), (total - el) / (periodMs * 0.5f)));
    for (int i = 0; i < 4; i++) servoAngle(i, 90 + O[i] * env + A[i] * env * sin(ph + PH[i]));
    if (millis() - lastCheck > 100) { lastCheck = millis(); if (handStop()) { Serial.println("LEGS: hand = stop"); return false; } }
    delay(20);
  }
  return true;
}
void doMove(const String &m) {
  // "name:steps:periodMs:legDeg:footDeg" - the last three are optional (build 7), each kept inside safe limits
  String part[5]; int np = 0, from = 0;
  while (np < 5) { int c = m.indexOf(':', from); part[np++] = c < 0 ? m.substring(from) : m.substring(from, c); if (c < 0) break; from = c + 1; }
  String name = part[0]; int n = np > 1 ? constrain(part[1].toInt(), 1, MAX_STEPS) : 2;
  int per = np > 2 ? constrain(part[2].toInt(), 700, 3000) : 1100;
  float legA = np > 3 ? constrain(part[3].toFloat(), -35.0f, 35.0f) : 30, footA = np > 4 ? constrain(part[4].toFloat(), -25.0f, 25.0f) : 20;   // minus = the other foot first
  Serial.printf("LEGS: %s %d steps, %d ms, legs %.0f, feet %.0f\n", name.c_str(), n, per, legA, footA);
  if (!servosAttach()) return;
  if (name == "walk") gait(n, 1, per, legA, footA);
  else if (name == "back") gait(n, -1, per, legA, footA);
  else if (name == "left") gait(n, 1, per, legA, footA, -1);
  else if (name == "right") gait(n, 1, per, legA, footA, 1);
  else if (name == "center") delay(1500);                     // just stand in the middle for a moment
  for (int i = 0; i < 4; i++) servoAngle(i, 90);              // back to the middle, then let go
  delay(400); servosRelease();
}

void playTune(const String &t) {                              // "660:120,880:200,0:80" = pitch in Hz : length in ms, 0 Hz = pause
  int i = 0, notes = 0; unsigned long total = 0;
  while (i < (int)t.length() && notes < 64 && total < 15000) {
    int comma = t.indexOf(',', i); if (comma < 0) comma = t.length();
    int colon = t.indexOf(':', i); if (colon < 0 || colon > comma) break;
    int hz = t.substring(i, colon).toInt(), ms = constrain(t.substring(colon + 1, comma).toInt(), 10, 2000);
    if (hz >= 80 && hz <= 6000) beep(hz, ms, 0.35f * look.volume); else delay(ms);
    total += ms; notes++; i = comma + 1;
  }
}

void showPicture(long id) {                                   // 240 x 240 x 2 bytes straight onto the screen
  WiFiClient client; HTTPClient http;
  if (!openBrain(http, client, "/picture?id=" + String(id), 3000)) return;
  if (http.GET() == 200 && http.getSize() == 240 * 240 * 2) {
    static uint8_t buf[2048]; int left = 240 * 240 * 2; WiFiClient *s = http.getStreamPtr(); unsigned long last = millis();
    spiTft.beginTransaction(tftSpi); tftWindow(0, 0, 239, 239);
    digitalWrite(TFT_DC, HIGH); digitalWrite(TFT_CS, LOW);
    while (left > 0 && millis() - last < 2000) {
      int av = s->available(); if (av <= 0) { if (!s->connected()) break; delay(1); continue; }
      int n = s->readBytes(buf, min(min(av, left), (int)sizeof(buf)));
      if (n <= 0) break;
      spiTft.writeBytes(buf, n); left -= n; last = millis();
    }
    digitalWrite(TFT_CS, HIGH); spiTft.endTransaction();
    pictureOn = left == 0; if (!pictureOn) faceDirty = true;  // half a picture: go back to the eyes
  }
  http.end();
}

void sayWaiting(long id) {                                    // words the computer wants him to say without being asked
  WiFiClient client; HTTPClient http;
  if (!openBrain(http, client, "/sound?id=" + String(id), 8000)) return;
  if (http.GET() == 200) { playStream(http.getStreamPtr(), http.getSize()); drawBar(look.back, 0); lastSpokeAt = millis(); }
  http.end();
}

void updateProgram(int build) {                               // fetch a new program and restart into it
  static int failed = 0, failedBuild = 0;
  if (failedBuild == build && failed >= 2) return;            // the same program failed twice: stop trying
  if (failedBuild != build) { failedBuild = build; failed = 0; }
  Serial.printf("UPDATE: program %d -> %d\n", FW_BUILD, build);
  for (int i = 0; i < 4; i++) digitalWrite(SERVO_PIN[i], LOW);
  WiFiClient client; HTTPClient http; bool ok = false;
  const char *want[] = {"X-MD5"};
  if (openBrain(http, client, "/firmware?build=" + String(build), 8000)) {
    http.collectHeaders(want, 1);
    int code = http.GET(), size = http.getSize(); String md5 = http.header("X-MD5");
    Preferences mem; mem.begin("otto", false);                // remembers over a restart which program was already tried
    if (code == 200 && md5.length() == 32 && md5 == mem.getString("tried", "")) {
      Serial.println("UPDATE refused: this very program was tried already and did not stay"); failed = 1;   // failed++ below ends it
    } else if (code == 200 && size > 100000 && md5.length() == 32 && Update.begin(size)) {
      Update.setMD5(md5.c_str());
      static uint8_t buf[2048]; int left = size, shown = -1; WiFiClient *s = http.getStreamPtr(); unsigned long last = millis();
      while (left > 0 && millis() - last < 8000) {
        int av = s->available(); if (av <= 0) { if (!s->connected()) break; delay(1); continue; }
        int n = s->readBytes(buf, min(min(av, left), (int)sizeof(buf)));
        if (n <= 0 || (int)Update.write(buf, n) != n) break;
        left -= n; last = millis();
        int pct = (int)(100LL * (size - left) / size); if (pct / 4 != shown) { shown = pct / 4; drawBar(YELLOW, pct); }
      }
      ok = left == 0 && Update.end();                         // end() also checks the MD5 sum
      if (!ok) { Serial.printf("UPDATE failed: %s\n", Update.errorString()); Update.abort(); }
    } else Serial.printf("UPDATE refused: code %d, size %d\n", code, size);
    if (ok) mem.putString("tried", md5);
    mem.end(); http.end();
  }
  if (ok) { Serial.println("UPDATE ok, restarting"); beep(880, 100); beep(1320, 160); delay(200); ESP.restart(); }
  failed++; drawBar(RED, 100); beep(220, 300); delay(500); drawBar(look.back, 0);
}

// The core asks this before setup(): "true" = do not call the new program good yet, we will say so ourselves.
extern "C" bool verifyRollbackLater() { return true; }
void programIsGood() {
  static bool done = false; if (done) return; done = true;
  esp_ota_mark_app_valid_cancel_rollback();                   // harmless when the program came over the cable
  Serial.printf("PROGRAM %d confirmed (WiFi and computer work)\n", FW_BUILD);
}

bool askWhatsNew() {                                          // false = the computer did not answer
  WiFiClient client; HTTPClient http; String body;
  // build 14: also tells the computer why he last restarted (9 = brownout = battery too weak), how long he is up and the WiFi signal
  if (!openBrain(http, client, "/next?rev=" + String(revSeen) + "&build=" + String(FW_BUILD) + "&boot=" + String((int)esp_reset_reason())
                 + "&up=" + String(millis() / 1000) + "&rssi=" + String(WiFi.RSSI()), 1500)) return false;
  int code = http.GET(); if (code == 200) body = http.getString(); http.end();
  if (code != 200 || !body.startsWith("otto1\n")) return false;
  long rev = revSeen, say = saySeen, pic = picSeen, tuneId = tuneSeen, moveId = moveSeen; int build = 0; String tune, move; Look n = look; int turn = screenTurn;
  int i = 6;
  while (i < (int)body.length()) {                            // one "name=value" on each line; unknown names are skipped
    int e = body.indexOf('\n', i); if (e < 0) e = body.length();
    int q = body.indexOf('=', i);
    if (q > i && q < e) {
      String k = body.substring(i, q), v = body.substring(q + 1, e); long a = v.toInt();
      if (k == "rev") rev = a; else if (k == "say") say = a; else if (k == "pic") pic = a; else if (k == "fw") build = a;
      else if (k == "tuneid") tuneId = a; else if (k == "tune") tune = v;
      else if (k == "moveid") moveId = a; else if (k == "move") move = v;
      else if (k == "trims") { int t[4] = {0, 0, 0, 0}, j = 0, f = 0; while (j < 4) { int c = v.indexOf(',', f); t[j++] = constrain((c < 0 ? v.substring(f) : v.substring(f, c)).toInt(), -25, 25); if (c < 0) break; f = c + 1; } for (j = 0; j < 4; j++) trimDeg[j] = t[j]; }
      else if (k == "turn") turn = constrain(a, 0, 3);
      else if (k == "eye") n.eye = a; else if (k == "pupil") n.pupil = a; else if (k == "back") n.back = a;
      else if (k == "r") n.r = constrain(a, 10, 58); else if (k == "dx") n.dx = constrain(a, 20, 90); else if (k == "y") n.y = constrain(a, 82, 127);
      else if (k == "lidtop") n.lidTop = constrain(a, 0, 100); else if (k == "lidlow") n.lidLow = constrain(a, 0, 100);
      else if (k == "slant") n.slant = constrain(a, -20, 20); else if (k == "px") n.px = constrain(a, -30, 30); else if (k == "py") n.py = constrain(a, -30, 30);
      else if (k == "size") n.size = constrain(a, 0, 50); else if (k == "blink") n.blink = a != 0;
      else if (k == "volume") n.volume = constrain(v.toFloat(), 0.05f, VOLUME_MAX);
    }
    i = e + 1;
  }
  if (firstAsk) { firstAsk = false; saySeen = say; tuneSeen = tuneId; moveSeen = moveId; picSeen = 0; }   // old orders are never redone
  if (rev != revSeen) {
    revSeen = rev; look = n;
    if (turn != screenTurn) { screenTurn = turn; tftTurn(); }
    if (pic == 0) pictureOn = false;
    faceDirty = true;
  }
  if (pic != picSeen) { if (pic > 0) { showPicture(pic); faceDirty = !pictureOn; if (pictureOn) picSeen = pic; } else { picSeen = 0; pictureOn = false; faceDirty = true; } }
  if (faceDirty && !pictureOn) redrawAll(true);
  if (tuneId != tuneSeen) { tuneSeen = tuneId; playTune(tune); }
  if (say != saySeen) { saySeen = say; sayWaiting(say); }
  if (moveId != moveSeen) { moveSeen = moveId; doMove(move); }
  static int rounds = 0;                                      // the program is good only after 3 full rounds: settings, drawing and sound worked
  if (rounds < 3 && ++rounds == 3) programIsGood();
  if (rounds >= 3 && build > FW_BUILD) updateProgram(build);  // never replace the last good program with an unproven one running
  return true;
}

void setup() {
  for (int i = 0; i < 4; i++) { pinMode(SERVO_PIN[i], OUTPUT); digitalWrite(SERVO_PIN[i], LOW); }   // no signal = relaxed motors, no twitching
  Serial.begin(115200); delay(300);
  Serial.printf("\notto_v2_live  program %d  built %s %s  reset reason %d\n", FW_BUILD, __DATE__, __TIME__, (int)esp_reset_reason());

  tftBegin();
  redrawAll(false);
  if (esp_reset_reason() == ESP_RST_BROWNOUT) {               // build 14: he restarted because the battery voltage dropped
    Serial.println("RESTART CAUSE: BROWNOUT - the battery is too weak (charge it or use the USB cable)");
    tftRect(0, 196, 240, 20, RED); tftRect(0, 0, 240, 6, RED); // red lines top and bottom = "battery"
  }

  i2s.setPins(I2S_BCLK, I2S_WS, I2S_DOUT, I2S_DIN);
  soundOk = i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
  if (!soundOk) Serial.println("SOUND: I2S did not start");
  beep(660, 120);

  Wire.begin(TOF_SDA, TOF_SCL, 400000);
  tof.setTimeout(100);
  tofOk = tof.init();
  if (tofOk) tof.startContinuous();
  Serial.printf("DISTANCE SENSOR: %s\n", tofOk ? "found" : "NOT FOUND - the hand cannot start listening, use 't' in the Serial Monitor");

  recMax = (size_t)SAMPLE_RATE * MAX_RECORD_S;
  recBuf = (int16_t *)ps_malloc(recMax * sizeof(int16_t));    // 256 kB in the extra PSRAM memory
  if (!recBuf) { recMax = (size_t)SAMPLE_RATE * 3; recBuf = (int16_t *)malloc(recMax * sizeof(int16_t)); }   // no PSRAM: 3 s in normal memory
  Serial.printf("MEMORY: room for %.0f s of sound%s\n", recBuf ? recMax / (float)SAMPLE_RATE : 0.0f, recBuf ? "" : " - NONE, recording is off");

  int16_t block[MIC_BLOCK]; int level = 0, top = 0; bool allZero = true;
  for (int i = 0; i < 30; i++) readMic(block, nullptr);       // the microphone needs a moment to settle after power-on: throw that away
  long sumLevel = 0;
  for (int i = 0; i < 20; i++) { int got = readMic(block, &level); sumLevel += level; if (level > top) top = level; for (int k = 0; k < got; k++) if (block[k] != 0) allZero = false; }
  noiseFloor = constrain(sumLevel / 20.0f, 20.0f, 55.0f);         // build 11: start from the room's real level, not a guess
  Serial.printf("MICROPHONE: loudest level in 0.3 s after settling: %d of 100%s\n", top, allZero ? " - ONLY ZEROS, check SD, VDD and GND" : "");
  if (allZero) drawBar(YELLOW, 100);

  drawWifiDot(false);
  WiFi.setAutoReconnect(true);
  if (wifiJoin()) { beep(880, 100); delay(80); beep(1320, 140); }
  Serial.printf("BRAIN: http://%s:%d   Hold a hand in front of the face to talk.\n", BRAIN_HOST, BRAIN_PORT);
}

unsigned long nearSince = 0, lastWifiTry = 0, nextAsk = 0;
bool waitForHandAway = true;               // start only when a hand APPEARS; a wall that is always near starts nothing

int16_t preBuf[PRE_BLOCKS][MIC_BLOCK]; int preLen[PRE_BLOCKS]; int preHead = 0;
// noiseFloor is declared at the top                                      // the room's own level, learned while nobody speaks

// Someone started speaking: record until ~1 s of quiet, then ask (same as the hand, but by sound).
void listenByVoice() {
  if (!recBuf) return;
  size_t n = 0;
  for (int k = 0; k < PRE_BLOCKS; k++) {                      // the ~0.3 s from before he noticed the voice
    int b = (preHead + k) % PRE_BLOCKS;
    if (n + preLen[b] <= recMax) { memcpy(recBuf + n, preBuf[b], preLen[b] * sizeof(int16_t)); n += preLen[b]; }
  }
  int16_t block[MIC_BLOCK]; int level = 0;
  unsigned long t0 = millis(), lastLoud = millis(), loudMs = 0, lastDraw = 0, prev = millis(); float levelSum = 0; int levelCnt = 0;
  drawBar(GREEN, 100);
  const size_t voiceMax = (size_t)SAMPLE_RATE * 8;            // a spoken wish fits in 8 s; noise must not block him for 12 s
  while (n + MIC_BLOCK <= min(recMax, voiceMax) && millis() - lastLoud < (unsigned long)VOICE_END_QUIET_MS) {
    int got = readMic(block, &level);
    memcpy(recBuf + n, block, got * sizeof(int16_t)); n += got; levelSum += level; levelCnt++;
    unsigned long now = millis();
    if (level > noiseFloor + VOICE_MARGIN * 3 / 4) { lastLoud = now; loudMs += now - prev; }
    prev = now;
    if (now - lastDraw > 150) { drawBar(GREEN, 30 + level * 70 / 100); lastDraw = now; }
  }
  Serial.printf("voice: heard %.1f s, of it loud %.1f s (floor %.0f)\n", (millis() - t0) / 1000.0f, loudMs / 1000.0f, noiseFloor);
  float avg = levelSum / max(1, levelCnt);
  if (loudMs < (unsigned long)VOICE_MIN_SPEECH_MS) { drawBar(look.back, 0); noiseFloor += (min(80.0f, avg) - noiseFloor) * 0.3f; return; }
  if (ask(n, true) == 204) noiseFloor += (min(80.0f, avg) - noiseFloor) * 0.3f;   // it was only the room: that loudness is the new "quiet"
  drawBar(look.back, 0);
}

void loop() {
  int16_t block[MIC_BLOCK]; int micLevel = 0;
  int gotMic = readMic(block, &micLevel);                     // keeps the microphone buffer empty, and listens for a voice
  memcpy(preBuf[preHead], block, gotMic * sizeof(int16_t)); preLen[preHead] = gotMic; preHead = (preHead + 1) % PRE_BLOCKS;
  {
    static unsigned long loudSince = 0;
    bool quietTime = millis() - lastSpokeAt < (unsigned long)VOICE_AFTER_SPEAK_MS;
    if (micLevel > noiseFloor + VOICE_MARGIN && !quietTime && !pictureOn) {
      if (loudSince == 0) loudSince = millis();
      if (millis() - loudSince >= (unsigned long)VOICE_START_MS) {
        loudSince = 0; listenByVoice(); picSeen = 0; nextAsk = millis();
        for (int k = 0; k < PRE_BLOCKS; k++) preLen[k] = 0;    // old sound must not go into the next question
      }
    } else {
      loudSince = 0;
      if (micLevel < noiseFloor + VOICE_MARGIN) noiseFloor += (micLevel - noiseFloor) * 0.01f;   // learn the room slowly
    }
  }

  int mm = handMm();
  if (mm > 0 && mm < 2000) {                                  // nearer hand, bigger pupils
    int p = map(constrain(mm, 40, 400), 40, 400, 34, 12);
    if (abs(p - pupilNow) >= 2) { pupilNow = p; if (!pictureOn && look.size == 0) drawFace(); }   // 2 steps: the sensor's noise must not redraw all the time
  }

  bool near = (mm > 0 && mm < HAND_NEAR_MM);
  if (!near) { nearSince = 0; if (mm < 0 || mm > HAND_AWAY_MM) waitForHandAway = false; }
  else if (!waitForHandAway) {
    if (nearSince == 0) nearSince = millis();
    if (millis() - nearSince >= (unsigned long)HAND_HOLD_MS) {
      listenAndAsk(whileHandNear);
      waitForHandAway = true; nearSince = 0;                  // one question per hand: take it away before the next
      picSeen = 0;                                            // the bar was drawn over a picture: fetch the picture again
      nextAsk = millis();                                     // he may have changed something with his answer: look at once
    }
  }

  static unsigned long nextBlink = 4000;
  if (look.blink && !pictureOn && !near && (long)(millis() - nextBlink) >= 0) {
    for (int c = 35; c <= 100; c += 32) drawFace(c);
    drawFace(100); delay(50);
    for (int c = 68; c > 0; c -= 34) drawFace(c);
    drawFace(); nextBlink = millis() + random(2500, 6500);
  }

  static bool wifiWasUp = false;                              // WiFi lost: ask it to rejoin every 20 s without stopping the loop
  bool up = wifiUp();
  if (up != wifiWasUp) { wifiWasUp = up; if (!pictureOn) drawWifiDot(up); Serial.println(up ? "WiFi is back" : "WiFi lost"); }
  if (!up && millis() - lastWifiTry > 20000) { lastWifiTry = millis(); WiFi.reconnect(); }
  if (up && (!near || waitForHandAway) && (long)(millis() - nextAsk) >= 0) {   // also when something keeps standing close to his face
    bool ok = askWhatsNew(); nextAsk = millis() + (ok ? ASK_EVERY_MS : ASK_AGAIN_AFTER_FAIL_MS);
    static bool wasOk = true; if (ok != wasOk) { wasOk = ok; if (!pictureOn) drawWifiDot(true, ok); }
    static int failsInRow = 0; failsInRow = ok ? 0 : failsInRow + 1;
    if (failsInRow >= 8) {                                    // build 15: "joined" but nothing gets through - join again, like a reset does
      failsInRow = 0; Serial.println("The computer did not answer 8 times in a row: joining the WiFi again, the normal way (new address)");
      { Preferences w; w.begin("wifi", false); w.putInt("ch", 0); w.end(); }   // build 16: forget the fast join (the old address may be dead)
      beep(330, 120); delay(60); beep(220, 220);                // build 19: you can hear that he is reconnecting
      wifiPower = (wifiPower == WIFI_POWER_15dBm) ? WIFI_POWER_19_5dBm : WIFI_POWER_15dBm;
      Serial.printf("WiFi power now %s\n", wifiPower == WIFI_POWER_15dBm ? "15 dBm" : "19.5 dBm");
      WiFi.disconnect(); delay(100); WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE); wifiJoin(); nextAsk = millis();
    }
  }

  if (Serial.available()) {
    char c = Serial.read();
    if (c == 't') { Serial.println("recording 4 s..."); listenAndAsk(forFourSeconds); }
    if (c == 'r') { screenTurn = (screenTurn + 1) % 4; tftTurn(); pictureOn = false; redrawAll(wifiUp()); Serial.printf("screen turn %d\n", screenTurn); }
    if (c == 'p') Serial.println(askWhatsNew() ? "the computer answers" : "NO answer from the computer");
  }
}
