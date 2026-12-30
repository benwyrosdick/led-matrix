#include <Arduino.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>

// Labels on 30-pin DevKits: GPIO 17 = TX2, GPIO 16 = RX2
HUB75_I2S_CFG::i2s_pins pins = {
  // Green and blue are swapped from the wiring table: this panel shows them reversed
  25, 27, 26,         // R1, G1, B1
  14, 13, 12,         // R2, G2, B2
  23, 19, 5, 17, -1,  // A, B, C, D, E (E unused on 64x32)
  4, 15, 16           // LAT, OE, CLK
};

MatrixPanel_I2S_DMA *display = nullptr;

void fill(const char *name, uint8_t r, uint8_t g, uint8_t b) {
  Serial.println(name);
  display->fillScreenRGB888(r, g, b);
  delay(1500);
}

void setup() {
  Serial.begin(115200);
  HUB75_I2S_CFG cfg(64, 32, 1, pins);
  cfg.clkphase = false;  // this panel flickers on pixel edges with the default (true)
  display = new MatrixPanel_I2S_DMA(cfg);
  if (!display->begin()) {
    Serial.println("Display init FAILED");
    while (true) delay(1000);
  }
  display->setBrightness8(40);  // 0-255, low to limit current draw
  Serial.println("Display init OK");
}

void loop() {
  fill("red", 255, 0, 0);
  fill("green", 0, 255, 0);
  fill("blue", 0, 0, 255);

  // Each row should light once, top to bottom: checks A/B/C/D
  Serial.println("row sweep");
  for (int y = 0; y < 32; y++) {
    display->clearScreen();
    display->drawFastHLine(0, y, 64, display->color565(255, 255, 255));
    delay(80);
  }

  // Border should touch all four edges: checks clock/latch alignment
  Serial.println("border + text");
  display->clearScreen();
  display->drawRect(0, 0, 64, 32, display->color565(0, 0, 255));
  display->setTextSize(1);
  display->setTextColor(display->color565(0, 255, 0));
  display->setCursor(14, 12);
  display->print("Hello!");
  delay(4000);
}
