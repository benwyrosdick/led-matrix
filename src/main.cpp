#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include "secrets.h"

// Hoover, Alabama (US Central, automatic daylight saving)
const char *TIMEZONE = "CST6CDT,M3.2.0,M11.1.0";
const char *WEATHER_URL =
    "https://api.open-meteo.com/v1/forecast?latitude=33.4054&longitude=-86.8114"
    "&current=temperature_2m,weather_code,is_day"
    "&daily=temperature_2m_max,temperature_2m_min"
    "&temperature_unit=fahrenheit&timezone=America%2FChicago&forecast_days=1";
const uint8_t BRIGHTNESS = 40;                     // 0-255
const uint32_t WEATHER_INTERVAL = 10 * 60 * 1000;  // ms
const uint32_t RETRY_INTERVAL = 30 * 1000;
const uint32_t STALE_AFTER = 60 * 60 * 1000;       // hide weather older than this

// Labels on 30-pin DevKits: GPIO 17 = TX2, GPIO 16 = RX2
HUB75_I2S_CFG::i2s_pins pins = {
  25, 26, 27,         // R1, G1, B1
  14, 12, 13,         // R2, G2, B2
  23, 19, 5, 17, -1,  // A, B, C, D, E (E unused on 64x32)
  4, 15, 16           // LAT, OE, CLK
};

struct Weather {
  bool valid = false;
  int temp = 0, high = 0, low = 0, code = 0;
  bool isDay = true;
  uint32_t fetchedAt = 0;
};

MatrixPanel_I2S_DMA *display = nullptr;
Weather weather;  // guarded by weatherLock
SemaphoreHandle_t weatherLock;

uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return display->color565(r, g, b); }

bool fetchWeather() {
  WiFiClientSecure client;
  client.setInsecure();  // public weather data, no secrets sent: skip cert checks
  HTTPClient http;
  http.setTimeout(10000);
  if (!http.begin(client, WEATHER_URL)) return false;
  int status = http.GET();
  if (status != 200) {
    Serial.printf("weather: HTTP %d\n", status);
    http.end();
    return false;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getString());
  http.end();
  if (err || !doc["current"]["temperature_2m"].is<float>()) {
    Serial.printf("weather: bad response (%s)\n", err.c_str());
    return false;
  }
  Weather w;
  w.valid = true;
  w.temp = lroundf(doc["current"]["temperature_2m"].as<float>());
  w.code = doc["current"]["weather_code"];
  w.isDay = doc["current"]["is_day"].as<int>() == 1;
  w.high = lroundf(doc["daily"]["temperature_2m_max"][0].as<float>());
  w.low = lroundf(doc["daily"]["temperature_2m_min"][0].as<float>());
  w.fetchedAt = millis();
  xSemaphoreTake(weatherLock, portMAX_DELAY);
  weather = w;
  xSemaphoreGive(weatherLock);
  Serial.printf("weather: %dF high %d low %d code %d\n", w.temp, w.high, w.low, w.code);
  return true;
}

// Runs separately so a slow request never freezes the clock
void weatherTask(void *) {
  for (;;) {
    bool ok = WiFi.status() == WL_CONNECTED && fetchWeather();
    vTaskDelay(pdMS_TO_TICKS(ok ? WEATHER_INTERVAL : RETRY_INTERVAL));
  }
}

void drawCloud(int x, int y, uint16_t c) {
  display->fillCircle(x + 3, y + 5, 2, c);
  display->fillCircle(x + 6, y + 3, 3, c);
  display->fillCircle(x + 10, y + 5, 2, c);
  display->fillRect(x + 3, y + 5, 8, 3, c);
}

// 13x13 icon from a WMO weather code
void drawIcon(int x, int y, int code, bool isDay) {
  uint16_t yellow = rgb(255, 180, 0), grey = rgb(130, 130, 150);
  uint16_t blue = rgb(0, 90, 255), white = rgb(255, 255, 255);
  if (code <= 2) {
    if (isDay) {
      display->fillCircle(x + 6, y + 6, 3, yellow);
      const int8_t rays[8][2] = {{6, 0}, {6, 12}, {0, 6}, {12, 6}, {2, 2}, {10, 2}, {2, 10}, {10, 10}};
      for (auto &r : rays) display->drawPixel(x + r[0], y + r[1], yellow);
    } else {
      display->fillCircle(x + 6, y + 6, 5, rgb(200, 200, 160));
      display->fillCircle(x + 9, y + 4, 4, 0);
    }
    if (code == 2) drawCloud(x, y + 5, grey);
  } else if (code == 3) {
    drawCloud(x, y + 2, grey);
  } else if (code == 45 || code == 48) {
    for (int i = 0; i < 4; i++) display->drawFastHLine(x + (i % 2), y + 2 + i * 3, 11, grey);
  } else {
    drawCloud(x, y, grey);
    bool snow = (code >= 71 && code <= 77) || code == 85 || code == 86;
    if (code >= 95) {
      display->drawLine(x + 7, y + 8, x + 5, y + 10, yellow);
      display->drawLine(x + 5, y + 10, x + 8, y + 10, yellow);
      display->drawLine(x + 8, y + 10, x + 6, y + 12, yellow);
    } else {
      for (int i = 0; i < 3; i++) {
        int px = x + 3 + i * 3, py = y + 9 + (i % 2);
        display->drawPixel(px, py, snow ? white : blue);
        display->drawPixel(snow ? px + 1 : px, snow ? py + 2 : py + 1, snow ? white : blue);
      }
    }
  }
}

void showMessage(const char *top, const char *bottom) {
  display->clearScreen();
  display->setTextSize(1);
  display->setTextColor(rgb(0, 160, 255));
  display->setCursor(2, 6);
  display->print(top);
  display->setCursor(2, 18);
  display->print(bottom);
  display->flipDMABuffer();
}

void drawClock(const tm &t) {
  xSemaphoreTake(weatherLock, portMAX_DELAY);
  Weather w = weather;
  xSemaphoreGive(weatherLock);
  bool fresh = w.valid && millis() - w.fetchedAt < STALE_AFTER;

  display->clearScreen();

  // Time: 12x16 digits, centred, with a narrow blinking colon
  char hour[3], minute[3], buf[12];
  snprintf(hour, sizeof hour, "%d", (t.tm_hour + 11) % 12 + 1);
  snprintf(minute, sizeof minute, "%02d", t.tm_min);
  int hourWidth = strlen(hour) * 12;
  int x = (64 - (hourWidth + 4 + 22)) / 2;
  uint16_t timeColor = rgb(255, 255, 255);
  display->setTextSize(2);
  display->setTextColor(timeColor);
  display->setCursor(x, 1);
  display->print(hour);
  if (t.tm_sec % 2 == 0) {
    display->fillRect(x + hourWidth, 4, 2, 2, timeColor);
    display->fillRect(x + hourWidth, 10, 2, 2, timeColor);
  }
  display->setCursor(x + hourWidth + 4, 1);
  display->print(minute);

  // Date
  display->setTextSize(1);
  display->setTextColor(rgb(0, 160, 255));
  strftime(buf, sizeof buf, "%a ", &t);
  display->setCursor(16, 17);
  display->print(buf);
  display->print(t.tm_mday);

  // Weather: current temperature, alternating with high/low every 5 s
  display->setCursor(16, 25);
  if (!fresh) {
    display->setTextColor(rgb(130, 130, 150));
    display->print("--");
  } else {
    drawIcon(1, 18, w.code, w.isDay);
    if ((t.tm_sec / 5) % 2 == 0) {
      display->setTextColor(rgb(0, 255, 80));
      display->print(w.temp);
      int cx = display->getCursorX();
      display->drawRect(cx, 25, 3, 3, rgb(0, 255, 80));
      display->setCursor(cx + 4, 25);
      display->print("F");
    } else {
      display->setTextColor(rgb(255, 90, 0));
      display->printf("H%d", w.high);
      display->setCursor(display->getCursorX() + 3, 25);
      display->setTextColor(rgb(0, 160, 255));
      display->printf("L%d", w.low);
    }
  }
  display->flipDMABuffer();
}

void setup() {
  Serial.begin(115200);
  weatherLock = xSemaphoreCreateMutex();

  HUB75_I2S_CFG cfg(64, 32, 1, pins);
  cfg.clkphase = false;    // this panel flickers on pixel edges with the default (true)
  cfg.double_buff = true;  // draw off-screen, then swap
  display = new MatrixPanel_I2S_DMA(cfg);
  if (!display->begin()) {
    Serial.println("Display init FAILED");
    while (true) delay(1000);
  }
  display->setBrightness8(BRIGHTNESS);
  display->setTextWrap(false);

  if (strcmp(WIFI_SSID, "your-network") == 0) {
    Serial.println("Set WiFi details in src/secrets.h");
    showMessage("Set WiFi", "secrets.h");
    while (true) delay(1000);
  }
  showMessage("WiFi", "connecting");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; WiFi.status() != WL_CONNECTED; i++) {
    delay(500);
    if (i == 40) {
      Serial.printf("WiFi not connected yet, status %d\n", WiFi.status());
      showMessage("WiFi fail", "retrying");
    }
    if (i == 120) ESP.restart();
  }
  Serial.println("WiFi connected");
  showMessage("Getting", "time...");
  configTzTime(TIMEZONE, "pool.ntp.org", "time.nist.gov");
  xTaskCreate(weatherTask, "weather", 12288, nullptr, 1, nullptr);
}

void loop() {
  static time_t last = 0;
  time_t now = time(nullptr);
  if (now > 1700000000 && now != last) {  // clock is set, and a new second began
    if (last == 0) Serial.printf("time synced: %s", ctime(&now));
    last = now;
    tm t;
    localtime_r(&now, &t);
    drawClock(t);
  }
  delay(20);
}
