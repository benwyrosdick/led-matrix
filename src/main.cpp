#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>
#include <time.h>
#if __has_include("secrets.h")
#include "secrets.h"  // local builds only; released firmware uses the saved details
#endif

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
const uint32_t UPDATE_INTERVAL = 15 * 60 * 1000;
const uint32_t HEALTH_TIMEOUT = 10 * 60 * 1000;    // undo an update that can't get online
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
Preferences prefs;
volatile int updatePercent = -1;  // -1 when no update is downloading

uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return display->color565(r, g, b); }

bool fetchWeather() {
  WiFiClientSecure client;
  client.useBuiltinCACertBundle();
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

// Tells the Arduino core to leave a new update unconfirmed. Until networkTask
// confirms it, any crash or reset makes the bootloader return to the old version.
bool verifyRollbackLater() { return true; }

bool updatePending() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

// Latest released version, or -1 if it couldn't be read
int latestVersion() {
  WiFiClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  http.setTimeout(10000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(client, "https://github.com/" UPDATE_REPO "/releases/latest/download/version.txt")) return -1;
  int status = http.GET();
  int version = status == 200 ? http.getString().toInt() : 0;
  http.end();
  if (version <= 0) {
    Serial.printf("update: check failed, HTTP %d\n", status);
    return -1;
  }
  return version;
}

void installVersion(int version) {
  Serial.printf("update: installing v%d\n", version);
  WiFiClientSecure client;
  client.useBuiltinCACertBundle();
  updatePercent = 0;
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.onProgress([](int done, int total) {
    if (total > 0) updatePercent = (int64_t)done * 100 / total;
  });
  String url = "https://github.com/" UPDATE_REPO "/releases/download/v" + String(version) + "/firmware.bin";
  if (httpUpdate.update(client, url) == HTTP_UPDATE_OK) {
    prefs.putInt("trying", version);
    Serial.println("update: installed, restarting");
    delay(200);
    ESP.restart();
  }
  Serial.printf("update: failed: %s\n", httpUpdate.getLastErrorString().c_str());
  updatePercent = -1;
}

// Returns true if GitHub could be reached
bool checkForUpdate() {
  int latest = latestVersion();
  if (latest < 0) return false;
  Serial.printf("update: running v%d, latest v%d\n", FW_VERSION, latest);
  if (updatePending()) {
    esp_ota_mark_app_valid_cancel_rollback();
    prefs.remove("trying");
    Serial.println("update: new version works, keeping it");
  }
  if (latest > FW_VERSION && latest != prefs.getInt("bad", 0)) installVersion(latest);
  return true;
}

// All internet requests run here, so a slow one never freezes the clock
void networkTask(void *) {
  uint32_t nextWeather = 0, nextUpdate = 0;
  for (;;) {
    uint32_t now = millis();
    // Checking certificates needs the right date
    bool online = WiFi.status() == WL_CONNECTED && time(nullptr) > 1700000000;
    if (online && (int32_t)(now - nextWeather) >= 0) {
      nextWeather = now + (fetchWeather() ? WEATHER_INTERVAL : RETRY_INTERVAL);
    }
    if (FW_VERSION > 0 && online && (int32_t)(now - nextUpdate) >= 0) {
      bool ok = checkForUpdate();
      nextUpdate = now + (ok || !updatePending() ? UPDATE_INTERVAL : RETRY_INTERVAL);
    }
    if (now > HEALTH_TIMEOUT && updatePending()) {
      Serial.println("update: new version can't get online, going back");
      esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    vTaskDelay(pdMS_TO_TICKS(500));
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
  Serial.printf("\nled-clock v%d\n", FW_VERSION);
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

  char version[12] = "dev build";
  if (FW_VERSION > 0) snprintf(version, sizeof version, "v%d", FW_VERSION);
  showMessage("Clock", version);
  delay(2500);

  prefs.begin("clock");
  int trying = prefs.getInt("trying", 0);
  if (trying && trying != FW_VERSION) {  // it was undone: don't install it again
    Serial.printf("update: v%d didn't work, skipping it\n", trying);
    prefs.putInt("bad", trying);
    prefs.remove("trying");
  }
#ifdef WIFI_SSID
  if (prefs.getString("ssid") != WIFI_SSID) prefs.putString("ssid", WIFI_SSID);
  if (prefs.getString("pass") != WIFI_PASS) prefs.putString("pass", WIFI_PASS);
#endif
  String ssid = prefs.getString("ssid"), pass = prefs.getString("pass");
  if (ssid.isEmpty()) {
    Serial.println("No WiFi details saved: flash a local build with src/secrets.h");
    showMessage("No WiFi", "details");
    while (true) delay(1000);
  }
  showMessage("WiFi", "connecting");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), pass.c_str());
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
  xTaskCreate(networkTask, "network", 16384, nullptr, 1, nullptr);
}

void loop() {
  if (updatePercent >= 0) {
    static int shown = -1;
    int pct = updatePercent;
    if (pct != shown) {
      shown = pct;
      char buf[8];
      snprintf(buf, sizeof buf, "%d%%", pct);
      showMessage("Updating", buf);
    }
    delay(50);
    return;
  }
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
