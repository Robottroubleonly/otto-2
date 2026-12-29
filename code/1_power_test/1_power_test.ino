/*
  OTTO 2 - POWER TEST. Load this one first. It needs no WiFi and no computer.
  Question: does the ESP32-S3 keep running when the board, the speaker and all four motors share one 3.7 V supply?

  Board: ESP32-S3-Zero. Arduino IDE: "ESP32S3 Dev Module", USB CDC On Boot: Enabled, Flash Size: 4MB, PSRAM: QSPI PSRAM, esp32 core 3.3.11.
  No libraries needed. Load it over USB with the switch OFF and all motors unplugged, then take the USB cable out.

  Wiring: motors 1, 2, TX (43), RX (44) - screen SCL 12, SDA 11, CS 10, DC 9 - amplifier BCLK 13, LRC 7, DIN 8.
  Power: bench supply 3.70 V. Limit 0.50 A without motors, 1.00 A with one motor, 3.00 A with four.

  What you see: GREEN screen + 1 beep = normal start. Then all four motors swing 45 - 135 degrees together, the green bar grows,
  a beep every 10 swings. After about 2.5 minutes: the whole screen GREEN + 3 beeps = pass.
  RED screen + 3 low beeps = the board restarted because the voltage dropped; a red square stays at the top for every such restart.
  !! Nothing on the motor shafts: the swing is wide.
*/
#include <SPI.h>
#include <ESP_I2S.h>
#include "esp_system.h"

// ---------- pins ----------
const int TFT_SCK = 12, TFT_MOSI = 11, TFT_CS = 10, TFT_DC = 9;
const int I2S_BCLK = 13, I2S_WS = 7, I2S_DOUT = 8, I2S_DIN = 6;
const int SERVO_PIN[4] = {1, 2, 43, 44};

// ---------- restart counters: this memory survives a restart, not a power-off ----------
RTC_NOINIT_ATTR uint32_t marker;
RTC_NOINIT_ATTR uint32_t brownouts;
RTC_NOINIT_ATTR uint32_t otherRestarts;

SPIClass spiTft(FSPI);
SPISettings tftSpi(27000000, MSBFIRST, SPI_MODE0);
const uint16_t BLACK = 0x0000, WHITE = 0xFFFF, RED = 0xF800, GREEN = 0x07E0, BLUE = 0x001F, YELLOW = 0xFFE0;

void tftCommand(uint8_t c) { digitalWrite(TFT_DC, LOW); digitalWrite(TFT_CS, LOW); spiTft.transfer(c); digitalWrite(TFT_CS, HIGH); }
void tftData(const uint8_t *d, int n) { digitalWrite(TFT_DC, HIGH); digitalWrite(TFT_CS, LOW); spiTft.writeBytes(d, n); digitalWrite(TFT_CS, HIGH); }
void tftWindow(int x0, int y0, int x1, int y1) {
  uint8_t ca[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t ra[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  tftCommand(0x2A); tftData(ca, 4); tftCommand(0x2B); tftData(ra, 4); tftCommand(0x2C);
}
void tftRect(int x, int y, int w, int h, uint16_t color) {
  if (w <= 0 || h <= 0) return;
  static uint8_t row[240 * 2];
  for (int i = 0; i < w; i++) { row[2 * i] = color >> 8; row[2 * i + 1] = color & 0xFF; }
  spiTft.beginTransaction(tftSpi);
  tftWindow(x, y, x + w - 1, y + h - 1);
  digitalWrite(TFT_DC, HIGH); digitalWrite(TFT_CS, LOW);
  for (int r = 0; r < h; r++) spiTft.writeBytes(row, w * 2);
  digitalWrite(TFT_CS, HIGH);
  spiTft.endTransaction();
}
void tftBegin() {
  pinMode(TFT_CS, OUTPUT); pinMode(TFT_DC, OUTPUT); digitalWrite(TFT_CS, HIGH);
  spiTft.begin(TFT_SCK, -1, TFT_MOSI, TFT_CS);
  spiTft.beginTransaction(tftSpi);
  tftCommand(0x01); delay(150);                       // programinis perkrovimas (RST kontaktas prijungtas prie 3V3)
  tftCommand(0x11); delay(120);
  uint8_t fmt = 0x55; tftCommand(0x3A); tftData(&fmt, 1);
  uint8_t dir = 0x00; tftCommand(0x36); tftData(&dir, 1);
  tftCommand(0x21);
  tftCommand(0x13); tftCommand(0x29); delay(20);
  spiTft.endTransaction();
}

// ---------- sound ----------
I2SClass i2s;
const int SR = 16000;
void beep(int hz, int ms, float level = 0.2f) {
  const int N = 256; static int32_t buf[N * 2];
  int total = SR * ms / 1000; static float phase = 0;
  for (int i = 0; i < total; i += N) {
    for (int k = 0; k < N; k++) {
      float env = 1.0f; int idx = i + k; if (idx < 300) env = idx / 300.0f; if (total - idx < 300) env = max(0, total - idx) / 300.0f;
      int32_t s = (int32_t)(sinf(phase) * level * env * 2147483647.0f); phase += 2 * PI * hz / SR; if (phase > 2 * PI) phase -= 2 * PI;
      buf[2 * k] = s; buf[2 * k + 1] = s;
    }
    i2s.write((uint8_t *)buf, sizeof(buf));
  }
}

// ---------- motors ----------
void servoAngle(int pin, int degrees_) {
  int us = map(degrees_, 0, 180, 500, 2500);
  ledcWrite(pin, (uint32_t)us * 16384 / 20000);
}
void allServos(int degrees_) { for (int i = 0; i < 4; i++) servoAngle(SERVO_PIN[i], degrees_); }

void drawSquares() {
  int x = 4;
  for (uint32_t i = 0; i < brownouts && x < 220; i++, x += 24) tftRect(x, 4, 20, 20, RED);
  for (uint32_t i = 0; i < otherRestarts && x < 220; i++, x += 24) tftRect(x, 4, 20, 20, YELLOW);
}

void setup() {
  Serial.begin(115200);

  esp_reset_reason_t reason = esp_reset_reason();
  if (marker != 0xB0B0CAFE || reason == ESP_RST_POWERON) { marker = 0xB0B0CAFE; brownouts = 0; otherRestarts = 0; }
  bool wasBrownout = (reason == ESP_RST_BROWNOUT);
  if (wasBrownout) brownouts++;
  else if (reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT) otherRestarts++;

  tftBegin();
  i2s.setPins(I2S_BCLK, I2S_WS, I2S_DOUT, I2S_DIN);
  i2s.begin(I2S_MODE_STD, SR, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);

  if (wasBrownout) {
    tftRect(0, 0, 240, 240, RED);
    for (int k = 0; k < 3; k++) { beep(220, 250); delay(150); }
    delay(1500);
  } else {
    tftRect(0, 0, 240, 240, GREEN);
    beep(880, 150);
    delay(800);
  }
  tftRect(0, 0, 240, 240, BLACK);
  drawSquares();
  Serial.printf("Start: reason=%d  brownouts=%u  other=%u\n", (int)reason, brownouts, otherRestarts);

  for (int i = 0; i < 4; i++) { ledcAttach(SERVO_PIN[i], 50, 14); }
  allServos(90); delay(500);
}

int cycle = 0;
const int CYCLES = 200;

void loop() {
  if (cycle >= CYCLES) return;

  allServos(45);  delay(350);
  allServos(135); delay(350);
  cycle++;

  if (cycle % 10 == 0) beep(660, 120);
  int w = cycle * 240 / CYCLES;
  tftRect(0, 110, w, 20, GREEN);
  if (cycle % 20 == 0) Serial.printf("cycle %d / %d\n", cycle, CYCLES);

  if (cycle == CYCLES) {
    allServos(90); delay(500);
    for (int i = 0; i < 4; i++) ledcDetach(SERVO_PIN[i]);
    bool passed = (brownouts == 0 && otherRestarts == 0);
    tftRect(0, 0, 240, 240, passed ? GREEN : RED);
    drawSquares();
    if (passed) { beep(660, 120); beep(880, 120); beep(1320, 250); }
    else { beep(330, 400); }
    Serial.printf("DONE: brownouts=%u  other=%u  -> %s\n", brownouts, otherRestarts, passed ? "PASS" : "FAIL");
  }
}
