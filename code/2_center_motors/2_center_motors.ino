/*
  Otto 2 - CENTER ALL FOUR MOTORS
  What it is for: puts the four leg and foot motors (servos) at their middle position, 90 degrees, and holds
  them there. Legs and feet are pushed onto the motor shafts only while the motors hold this middle. A leg
  put on at a random angle would stand crooked later (that is what happened on Otto 1).

  Board: ESP32-S3-Zero. Arduino IDE: "ESP32S3 Dev Module", USB CDC On Boot: Enabled, Flash Size: 4MB,
  PSRAM: QSPI PSRAM, esp32 core 3.3.11. No libraries needed.

  Wiring:
    Motors through the HUB board: left leg GPIO1 (F1), right leg GPIO2 (F2), left foot GPIO43 = TX (F3),
    right foot GPIO44 = RX (F4). Motor plug: brown = GND, red = +, orange = signal.
    Screen ST7789 240x240: SCL 12, SDA 11, CS 10, DC 9 (VCC, BL, RST on 3V3).
    Amplifier MAX98357A: BCLK 13, LRC 7, DIN 8. Microphone INMP441 SD on 6 (not used here).

  Power: lab supply 3.70 V, limit 3 A, on the two bare wires (red goes through the switch to BAT+, black to GND).
    The motors take their power from BAT+ on the HUB, never from the ESP.
    USB cable out while the motors are plugged in: the ESP 5V pin has no diode, and a USB port cannot feed four motors.

  What you see and hear:
    BLUE screen + 1 beep ........ started normally
    4 white squares, one by one .. each motor has gone to the middle (one motor every 0.7 s, so they do not
                                    all pull current in the same instant)
    2 beeps ...................... all four hold the middle. They keep holding until you switch off.
    RED screen + 3 low beeps ..... the board restarted because the voltage dipped (brownout). Motors stay
                                    off. Switch off and find out why before trying again.
    YELLOW screen ................ a motor output could not be set up. Motors stay off.

  Numbers: 90 degrees = 1500 microseconds pulse, 50 pulses per second (the same scale as 1_power_test:
  0..180 degrees -> 500..2500 us). 14-bit timer: ESP32-S3 allows at most 14 bits.
*/
#include <SPI.h>
#include <ESP_I2S.h>
#include "esp_system.h"

// ---------- pins ----------
const int TFT_SCK = 12, TFT_MOSI = 11, TFT_CS = 10, TFT_DC = 9;
const int I2S_BCLK = 13, I2S_WS = 7, I2S_DOUT = 8, I2S_DIN = 6;
const int SERVO_COUNT = 4;
const int SERVO_PIN[SERVO_COUNT] = {1, 2, 43, 44};        // left leg, right leg, left foot, right foot

// ---------- motor numbers ----------
const int SERVO_HZ = 50;                // pulses per second (standard for hobby servos)
const int SERVO_BITS = 14;              // timer resolution; ESP32-S3 maximum is 14
const int CENTER_US = 1500;             // pulse length for the middle (90 degrees), microseconds
const int PERIOD_US = 1000000 / SERVO_HZ;                 // 20000 us between pulses
const int STAGGER_MS = 700;             // pause between motors, so their start currents do not add up

// ---------- screen (ST7789, no library) ----------
SPIClass spiTft(FSPI);
SPISettings tftSpi(27000000, MSBFIRST, SPI_MODE0);
const uint16_t BLACK = 0x0000, WHITE = 0xFFFF, RED = 0xF800, BLUE = 0x001F, YELLOW = 0xFFE0;

void tftCommand(uint8_t c) { digitalWrite(TFT_DC, LOW); digitalWrite(TFT_CS, LOW); spiTft.transfer(c); digitalWrite(TFT_CS, HIGH); }
void tftData(const uint8_t *d, int n) { digitalWrite(TFT_DC, HIGH); digitalWrite(TFT_CS, LOW); spiTft.writeBytes(d, n); digitalWrite(TFT_CS, HIGH); }
void tftWindow(int x0, int y0, int x1, int y1) {
  uint8_t ca[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t ra[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  tftCommand(0x2A); tftData(ca, 4); tftCommand(0x2B); tftData(ra, 4); tftCommand(0x2C);
}
void tftRect(int x, int y, int w, int h, uint16_t color) {             // filled rectangle
  if (w <= 0 || h <= 0 || w > 240) return;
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
  tftCommand(0x01); delay(150);                         // software reset (the RST pin sits on 3V3)
  tftCommand(0x11); delay(120);                         // leave sleep
  uint8_t fmt = 0x55; tftCommand(0x3A); tftData(&fmt, 1);            // 16-bit colour
  uint8_t dir = 0x00; tftCommand(0x36); tftData(&dir, 1);
  tftCommand(0x21);                                     // inversion: these 240x240 screens need it for true colours
  tftCommand(0x13); tftCommand(0x29); delay(20);        // normal mode, display on
  spiTft.endTransaction();
}

// ---------- sound (MAX98357A over I2S) ----------
I2SClass i2s;
const int SAMPLE_RATE = 16000;
void beep(int hz, int ms, float volume = 0.2f) {
  const int N = 256; static int32_t buf[N * 2];
  int total = SAMPLE_RATE * ms / 1000; static float phase = 0;
  for (int i = 0; i < total; i += N) {
    for (int k = 0; k < N; k++) {
      float env = 1.0f; int idx = i + k;
      if (idx < 300) env = idx / 300.0f;                               // soft start and end, no click
      if (total - idx < 300) env = max(0, total - idx) / 300.0f;
      int32_t s = (int32_t)(sinf(phase) * volume * env * 2147483647.0f);
      phase += 2 * PI * hz / SAMPLE_RATE; if (phase > 2 * PI) phase -= 2 * PI;
      buf[2 * k] = s; buf[2 * k + 1] = s;
    }
    i2s.write((uint8_t *)buf, sizeof(buf));
  }
}

// ---------- the only function that writes to a motor ----------
void servoWriteUs(int pin, int us) {
  us = constrain(us, 500, 2500);                                       // never outside what the servo accepts
  ledcWrite(pin, (uint32_t)us * (1UL << SERVO_BITS) / PERIOD_US);      // 1500 us -> 1228 of 16384
}

void stopHere(uint16_t color) {          // show a colour and do nothing more; motors stay off
  tftRect(0, 0, 240, 240, color);
  while (true) delay(1000);
}

void setup() {
  Serial.begin(115200);
  esp_reset_reason_t reason = esp_reset_reason();
  Serial.printf("otto_v2_center  built %s %s  reset reason %d\n", __DATE__, __TIME__, (int)reason);

  tftBegin();
  i2s.setPins(I2S_BCLK, I2S_WS, I2S_DOUT, I2S_DIN);
  bool soundOk = i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);

  if (reason == ESP_RST_BROWNOUT) {      // the voltage dipped and the board restarted: do not drive the motors again
    tftRect(0, 0, 240, 240, RED);
    if (soundOk) for (int k = 0; k < 3; k++) { beep(220, 250); delay(150); }
    Serial.println("Brownout restart: motors stay off.");
    stopHere(RED);
  }

  tftRect(0, 0, 240, 240, BLUE);
  if (soundOk) beep(880, 150);
  delay(500);

  for (int i = 0; i < SERVO_COUNT; i++) {                              // one motor at a time
    if (!ledcAttach(SERVO_PIN[i], SERVO_HZ, SERVO_BITS)) {
      Serial.printf("Motor output %d (GPIO %d) could not be set up.\n", i + 1, SERVO_PIN[i]);
      for (int k = 0; k < i; k++) ledcDetach(SERVO_PIN[k]);            // release the ones already holding
      stopHere(YELLOW);
    }
    servoWriteUs(SERVO_PIN[i], CENTER_US);
    tftRect(20 + i * 55, 95, 40, 50, WHITE);                           // square number i+1 lights up
    Serial.printf("Motor %d at the middle (%d us).\n", i + 1, CENTER_US);
    delay(STAGGER_MS);
  }

  if (soundOk) { beep(880, 120); delay(120); beep(1320, 200); }
  Serial.println("All four hold the middle. Switch off to release.");
}

void loop() {
  delay(1000);                           // nothing to do: the timers keep sending the 1500 us pulses on their own
}
