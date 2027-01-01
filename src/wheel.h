#pragma once
// Reads the wheel on the ESP32-S3 board. Its three keys (K1 to K3) are on a
// PCA9557 input chip, which shares its wires with the sound chip.
#include <Arduino.h>
#include <Wire.h>
#include "controls.h"

const int INPUT_CHIP = 0x19;
QueueHandle_t wheelEvents = nullptr;  // for the main loop

// Which WheelKeys are down, or -1 if the chip didn't answer. A pressed key reads 0.
int readWheel() {
  Wire.beginTransmission(INPUT_CHIP);
  Wire.write(0);  // the input register
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(INPUT_CHIP, 1) != 1) return -1;
  int pins = ~Wire.read();
  return (pins & 1 << 1 ? ROLL_DOWN : 0) | (pins & 1 << 3 ? PRESS : 0) | (pins & 1 << 2 ? ROLL_UP : 0);  // K1, K2, K3
}

// A task of its own, so a slow web request doesn't make it miss a press
void wheelTask(void *) {
  WheelReader reader;
  for (;;) {
    int keys = readWheel();
    if (keys >= 0) {
      reader.update(keys, millis(), !menuOpen && !screenOff, [](WheelEvent event) { xQueueSend(wheelEvents, &event, 0); });
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void startWheel() {
  Wire.begin(1, 2, 100000);  // SDA, SCL, as in sound.h
  if (readWheel() < 0) {
    Serial.println("wheel: its chip didn't answer");
    return;
  }
  wheelEvents = xQueueCreate(8, sizeof(WheelEvent));
  xTaskCreate(wheelTask, "wheel", 3072, nullptr, 2, nullptr);
  Serial.println("wheel: ready");
}
