#pragma once
// The speaker on the ESP32-S3 board: an ES8311 sound chip and an amplifier.
// Pins and chip address were read from the board's original firmware.
#include <Arduino.h>
#include <ESP_I2S.h>
#include <Wire.h>
#include "effects.h"

const int AMPLIFIER_PIN = 3;
const int SOUND_CHIP = 0x18;
I2SClass speaker;
volatile bool soundPlaying = false;

bool writeSoundChip(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(SOUND_CHIP);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

int readSoundChip(uint8_t reg) {
  Wire.beginTransmission(SOUND_CHIP);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(SOUND_CHIP, 1) != 1) return -1;
  return Wire.read();
}

// Gets the sound chip ready, the first time only. Returns an error message, or nullptr.
const char *startSound() {
  static bool ready = false;
  if (ready) return nullptr;
  pinMode(AMPLIFIER_PIN, OUTPUT);
  digitalWrite(AMPLIFIER_PIN, LOW);
  Wire.begin(1, 2, 100000);  // SDA, SCL
  if (readSoundChip(0xFD) != 0x83 || readSoundChip(0xFE) != 0x11) return "the sound chip didn't answer";
  static bool streaming = false;
  if (!streaming) {
    speaker.setPins(48, 21, 14, -1, 38);  // BCLK, LRCK, data out, data in, MCLK
    streaming = speaker.begin(I2S_MODE_STD, SOUND_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    if (!streaming) return "the sound output didn't start";
  }
  bool ok = writeSoundChip(0x00, 0x1F);  // reset
  delay(20);
  static const uint8_t SETUP[][2] = {
    {0x00, 0x00}, {0x00, 0x80},                                            // power on, clocks come from the ESP32
    {0x01, 0x3F}, {0x02, 0x00}, {0x03, 0x10}, {0x04, 0x20}, {0x05, 0x00},  // clock dividers for MCLK = 256 x rate
    {0x06, 0x03}, {0x07, 0x00}, {0x08, 0xFF},
    {0x09, 0x0C}, {0x0A, 0x0C},                                            // 16-bit I2S
    {0x0D, 0x01}, {0x0E, 0x02}, {0x12, 0x00}, {0x13, 0x10}, {0x1C, 0x6A}, {0x37, 0x08},  // turn on the output
    {0x31, 0x00},                                                          // unmute
  };
  for (auto &s : SETUP) ok &= writeSoundChip(s[0], s[1]);
  if (!ok) return "the sound chip couldn't be set up";
  ready = true;
  return nullptr;
}

// Plays one sound. Runs as its own task so the display keeps going.
void soundTask(void *kind) {
  static int16_t buffer[512];  // left and right
  ScoreSound *sound = new ScoreSound((Celebration::Kind)(intptr_t)kind);
  digitalWrite(AMPLIFIER_PIN, HIGH);
  delay(50);
  uint32_t busy = 0;
  int silence = SOUND_RATE / 5;  // at the end, so it finishes before the amplifier goes off
  while (silence > 0) {
    uint32_t started = micros();
    for (int i = 0; i < 512; i += 2) {
      bool done = sound->done();
      silence -= done;
      buffer[i] = buffer[i + 1] = done ? 0 : sound->next() * 20000;
    }
    busy += micros() - started;
    speaker.write((uint8_t *)buffer, sizeof buffer);
  }
  digitalWrite(AMPLIFIER_PIN, LOW);
  delete sound;
  Serial.printf("sound: took %u ms to make\n", (unsigned)(busy / 1000));
  soundPlaying = false;
  vTaskDelete(nullptr);
}

// volume is 5 to 100. Returns an error message, or nullptr.
const char *playSound(Celebration::Kind kind, int volume) {
  if (soundPlaying) return "the last sound is still playing";
  if (const char *error = startSound()) return error;
  if (!writeSoundChip(0x32, 0x83 + volume * 0x3C / 100)) return "the sound chip didn't answer";  // half decibels, 0xBF is full
  soundPlaying = true;
  if (xTaskCreate(soundTask, "sound", 4096, (void *)(intptr_t)kind, 2, nullptr) == pdPASS) return nullptr;
  soundPlaying = false;
  return "not enough memory";
}
