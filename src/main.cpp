#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>
#include <time.h>
#include "settings.h"
#if __has_include("secrets.h")
#include "secrets.h"  // local builds only; released firmware uses the saved details
#endif

const uint32_t WEATHER_INTERVAL = 10 * 60 * 1000;  // ms
const uint32_t RETRY_INTERVAL = 30 * 1000;
const uint32_t UPDATE_INTERVAL = 15 * 60 * 1000;
const uint32_t HEALTH_TIMEOUT = 10 * 60 * 1000;    // undo an update that can't get online
const uint32_t STALE_AFTER = 60 * 60 * 1000;       // hide weather older than this

// Labels on 30-pin DevKits: GPIO 17 = TX2, GPIO 16 = RX2
HUB75_I2S_CFG::i2s_pins pins = {
  // Green and blue are swapped from the wiring table: this panel shows them reversed
  25, 27, 26,         // R1, G1, B1
  14, 13, 12,         // R2, G2, B2
  23, 19, 5, 17, -1,  // A, B, C, D, E (E unused on 64x32)
  4, 15, 16           // LAT, OE, CLK
};

struct Weather {
  bool valid = false;
  int temp = 0, high = 0, low = 0, code = 0;
  bool isDay = true;
  int sunrise = -1, sunset = -1;  // minutes after midnight, -1 if unknown
  uint32_t fetchedAt = 0;
};

MatrixPanel_I2S_DMA *display = nullptr;
GFXcanvas16 canvas(64, 32);  // everything is drawn here first, so the settings page can show it too
// Shared between the main loop and networkTask, guarded by stateLock
Weather weather;
Settings settings;
uint32_t weatherRequest = 0;  // goes up when a settings change makes the weather outdated

SemaphoreHandle_t stateLock;
Preferences prefs;
WebServer server(80);
bool redraw = false;
// Reported to the settings page; set by networkTask
enum UpdateState { UPDATE_IDLE, UPDATE_CHECKING, UPDATE_CURRENT, UPDATE_INSTALLING, UPDATE_SKIPPED, UPDATE_FAILED };
const char *const UPDATE_STATES[] = {"idle", "checking", "current", "installing", "skipped", "failed"};
volatile UpdateState updateState = UPDATE_IDLE;
volatile int updateLatest = 0;
volatile bool updateRequested = false;  // the page's button was pressed
volatile int updatePercent = -1;  // -1 when no update is downloading

uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return display->color565(r, g, b); }

extern const char indexHtml[] asm("_binary_web_index_html_start");
extern const char timezonesJson[] asm("_binary_web_timezones_json_start");

// "2026-12-29T06:50" -> 410
int minutesOfDay(const char *iso) {
  int hour, minute;
  if (!iso || sscanf(iso, "%*d-%*d-%*dT%d:%d", &hour, &minute) != 2) return -1;
  return hour * 60 + minute;
}

bool fetchWeather() {
  xSemaphoreTake(stateLock, portMAX_DELAY);
  uint32_t request = weatherRequest;
  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + String(settings.lat, 4) +
               "&longitude=" + String(settings.lon, 4) +
               "&current=temperature_2m,weather_code,is_day"
               "&daily=temperature_2m_max,temperature_2m_min,sunrise,sunset&timezone=auto&forecast_days=1"
               "&temperature_unit=" + (settings.celsius ? "celsius" : "fahrenheit");
  xSemaphoreGive(stateLock);

  WiFiClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  http.setTimeout(10000);
  if (!http.begin(client, url)) return false;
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
  w.sunrise = minutesOfDay(doc["daily"]["sunrise"][0]);
  w.sunset = minutesOfDay(doc["daily"]["sunset"][0]);
  w.fetchedAt = millis();
  xSemaphoreTake(stateLock, portMAX_DELAY);
  if (request == weatherRequest) weather = w;  // else settings changed meanwhile
  xSemaphoreGive(stateLock);
  Serial.printf("weather: %d high %d low %d code %d\n", w.temp, w.high, w.low, w.code);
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
  updateState = UPDATE_INSTALLING;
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
  updateState = UPDATE_FAILED;
}

// Returns true if GitHub could be reached
bool checkForUpdate() {
  updateState = UPDATE_CHECKING;
  int latest = latestVersion();
  if (latest < 0) {
    updateState = UPDATE_FAILED;
    return false;
  }
  updateLatest = latest;
  Serial.printf("update: running v%d, latest v%d\n", FW_VERSION, latest);
  if (updatePending()) {
    esp_ota_mark_app_valid_cancel_rollback();
    prefs.remove("trying");
    Serial.println("update: new version works, keeping it");
  }
  if (latest <= FW_VERSION) updateState = UPDATE_CURRENT;
  else if (latest == prefs.getInt("bad", 0)) updateState = UPDATE_SKIPPED;
  else installVersion(latest);
  return true;
}

// All internet requests run here, so a slow one never freezes the clock
void networkTask(void *) {
  uint32_t nextWeather = 0, nextUpdate = 0, lastRequest = 0;
  for (;;) {
    uint32_t now = millis();
    // Checking certificates needs the right date
    bool online = WiFi.status() == WL_CONNECTED && time(nullptr) > 1700000000;
    uint32_t request = weatherRequest;
    if (online && (request != lastRequest || (int32_t)(now - nextWeather) >= 0)) {
      lastRequest = request;
      nextWeather = now + (fetchWeather() ? WEATHER_INTERVAL : RETRY_INTERVAL);
    }
    if (FW_VERSION > 0 && online && (updateRequested || (int32_t)(now - nextUpdate) >= 0)) {
      updateRequested = false;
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

// Puts the finished image on the panel
void present() {
  display->drawRGBBitmap(0, 0, canvas.getBuffer(), canvas.width(), canvas.height());
  display->flipDMABuffer();
}

void drawCloud(int x, int y, uint16_t c) {
  canvas.fillCircle(x + 3, y + 5, 2, c);
  canvas.fillCircle(x + 6, y + 3, 3, c);
  canvas.fillCircle(x + 10, y + 5, 2, c);
  canvas.fillRect(x + 3, y + 5, 8, 3, c);
}

// 13x13 icon from a WMO weather code
void drawIcon(int x, int y, int code, bool isDay) {
  uint16_t yellow = rgb(255, 180, 0), grey = rgb(130, 130, 150);
  uint16_t blue = rgb(0, 90, 255), white = rgb(255, 255, 255);
  if (code <= 2) {
    if (isDay) {
      canvas.fillCircle(x + 6, y + 6, 3, yellow);
      const int8_t rays[8][2] = {{6, 0}, {6, 12}, {0, 6}, {12, 6}, {2, 2}, {10, 2}, {2, 10}, {10, 10}};
      for (auto &r : rays) canvas.drawPixel(x + r[0], y + r[1], yellow);
    } else {
      canvas.fillCircle(x + 6, y + 6, 5, rgb(200, 200, 160));
      canvas.fillCircle(x + 9, y + 4, 4, 0);
    }
    if (code == 2) drawCloud(x, y + 5, grey);
  } else if (code == 3) {
    drawCloud(x, y + 2, grey);
  } else if (code == 45 || code == 48) {
    for (int i = 0; i < 4; i++) canvas.drawFastHLine(x + (i % 2), y + 2 + i * 3, 11, grey);
  } else {
    drawCloud(x, y, grey);
    bool snow = (code >= 71 && code <= 77) || code == 85 || code == 86;
    if (code >= 95) {
      canvas.drawLine(x + 7, y + 8, x + 5, y + 10, yellow);
      canvas.drawLine(x + 5, y + 10, x + 8, y + 10, yellow);
      canvas.drawLine(x + 8, y + 10, x + 6, y + 12, yellow);
    } else {
      for (int i = 0; i < 3; i++) {
        int px = x + 3 + i * 3, py = y + 9 + (i % 2);
        canvas.drawPixel(px, py, snow ? white : blue);
        canvas.drawPixel(snow ? px + 1 : px, snow ? py + 2 : py + 1, snow ? white : blue);
      }
    }
  }
}

void showMessage(const char *top, const char *bottom) {
  canvas.fillScreen(0);
  canvas.setTextSize(1);
  canvas.setTextColor(rgb(0, 160, 255));
  canvas.setCursor(2, 6);
  canvas.print(top);
  canvas.setCursor(2, 18);
  canvas.print(bottom);
  present();
}

// Sunrise or sunset: an arrow up or down, then the time
void drawSunTime(int x, int y, int minutes, bool rising, bool hour24) {
  uint16_t color = rising ? rgb(255, 180, 0) : rgb(255, 90, 0);
  for (int i = 0; i < 3; i++) {  // arrowhead
    canvas.drawFastHLine(x + 2 - i, rising ? y + i : y + 6 - i, 1 + 2 * i, color);
  }
  canvas.drawFastVLine(x + 2, y, 7, color);
  char buf[12];
  int hour = minutes / 60;
  snprintf(buf, sizeof buf, hour24 ? "%02d:%02d" : "%d:%02d", hour24 ? hour : (hour + 11) % 12 + 1, minutes % 60);
  canvas.setTextColor(color);
  canvas.setCursor(x + 7, y);
  canvas.print(buf);
}

void drawClock(const tm &t, time_t now) {
  xSemaphoreTake(stateLock, portMAX_DELAY);
  Weather w = weather;
  Settings s = settings;
  xSemaphoreGive(stateLock);
  bool fresh = w.valid && millis() - w.fetchedAt < STALE_AFTER;

  canvas.fillScreen(0);

  // Time: 12x16 digits, centred, with a narrow blinking colon
  char hour[4], minute[4], buf[12];
  if (s.hour24) snprintf(hour, sizeof hour, "%02d", t.tm_hour % 24);
  else snprintf(hour, sizeof hour, "%d", (t.tm_hour + 11) % 12 + 1);
  snprintf(minute, sizeof minute, "%02d", t.tm_min % 60);
  int hourWidth = strlen(hour) * 12;
  bool ampm = s.ampm && !s.hour24;
  int width = hourWidth + 4 + 22 + (ampm ? 13 : 0);  // at most 63 of 64 pixels
  int x = (64 - width) / 2;
  uint16_t timeColor = rgb(255, 255, 255);
  canvas.setTextSize(2);
  canvas.setTextColor(timeColor);
  canvas.setCursor(x, 1);
  canvas.print(hour);
  if (t.tm_sec % 2 == 0) {
    canvas.fillRect(x + hourWidth, 4, 2, 2, timeColor);
    canvas.fillRect(x + hourWidth, 10, 2, 2, timeColor);
  }
  canvas.setCursor(x + hourWidth + 4, 1);
  canvas.print(minute);
  if (ampm) {
    canvas.setTextSize(1);
    canvas.setTextColor(rgb(130, 130, 150));
    canvas.setCursor(x + hourWidth + 4 + 24, 1);
    canvas.print(t.tm_hour < 12 ? "AM" : "PM");
  }

  // Weather text that is turned on; high and low share a screen
  enum Page { TEMP, RANGE, SUNRISE, SUNSET };
  Page pages[4];
  int count = 0;
  if (s.showTemp) pages[count++] = TEMP;
  if (s.showHigh || s.showLow) pages[count++] = RANGE;
  if (s.showSunrise && w.sunrise >= 0) pages[count++] = SUNRISE;
  if (s.showSunset && w.sunset >= 0) pages[count++] = SUNSET;

  // Centres each line in the space right of the icon, or across the panel without it
  const int start = s.showIcon ? 16 : 0;
  auto left = [&](int width) { return start + (64 - start - width) / 2; };
  if (s.showIcon && fresh) drawIcon(1, 18, w.code, w.isDay);

  // Date, in the middle of the space if there is no weather text
  strftime(buf, sizeof buf, "%a ", &t);
  String date = String(buf) + String(t.tm_mday);
  canvas.setTextSize(1);
  canvas.setTextColor(rgb(0, 160, 255));
  canvas.setCursor(left(date.length() * 6 - 1), count ? 17 : 21);
  canvas.print(date);

  const int y = 25;
  if (count && !fresh) {
    canvas.setTextColor(rgb(130, 130, 150));
    canvas.setCursor(left(11), y);
    canvas.print("--");
  } else if (count) {
    switch (pages[(now / 5) % count]) {
      case TEMP: {
        uint16_t color = rgb(0, 255, 80);
        String temp(w.temp);
        int x = left(temp.length() * 6 + 9);
        canvas.setTextColor(color);
        canvas.setCursor(x, y);
        canvas.print(temp);
        x += temp.length() * 6;
        canvas.drawRect(x, y, 3, 3, color);  // degree sign
        canvas.setCursor(x + 4, y);
        canvas.print(s.celsius ? "C" : "F");
        break;
      }
      case RANGE: {
        String high = s.showHigh ? "H" + String(w.high) : String("");
        String low = s.showLow ? "L" + String(w.low) : String("");
        int chars = high.length() + low.length();
        int gap = s.showHigh && s.showLow ? constrain(48 - 6 * chars, 0, 3) : 0;
        int x = left(chars * 6 + gap - 1);
        canvas.setTextColor(rgb(255, 90, 0));
        canvas.setCursor(x, y);
        canvas.print(high);
        canvas.setTextColor(rgb(0, 160, 255));
        canvas.setCursor(x + high.length() * 6 + gap, y);
        canvas.print(low);
        break;
      }
      case SUNRISE:
      case SUNSET: {
        bool rising = pages[(now / 5) % count] == SUNRISE;
        int minutes = rising ? w.sunrise : w.sunset;
        int digits = s.hour24 || (minutes / 60 + 11) % 12 + 1 >= 10 ? 5 : 4;
        drawSunTime(left(7 + digits * 6 - 1), y, minutes, rising, s.hour24);
        break;
      }
    }
  }
  present();
}

void loadSettings() {
  JsonDocument doc;
  Settings loaded;
  if (deserializeJson(doc, prefs.getString("settings", "{}")) == DeserializationError::Ok &&
      !loaded.fromJson(doc.as<JsonObjectConst>())) {
    settings = loaded;
  }
}

void sendSettings() {
  JsonDocument doc;
  doc["version"] = FW_VERSION;
  settings.toJson(doc["settings"].to<JsonObject>());
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

// Browsers only let the clock's own page send JSON here, not other websites
bool requireJson() {
  if (server.header("Content-Type").startsWith("application/json")) return true;
  server.send(415, "text/plain", "expected JSON");
  return false;
}

void sendUpdateStatus() {
  JsonDocument doc;
  doc["version"] = FW_VERSION;
  doc["state"] = UPDATE_STATES[updateState];
  doc["latest"] = (int)updateLatest;
  doc["percent"] = max(0, (int)updatePercent);
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

void handleUpdateRequest() {
  if (!requireJson()) return;
  if (FW_VERSION > 0 && updateState != UPDATE_CHECKING && updateState != UPDATE_INSTALLING) {
    updateState = UPDATE_CHECKING;
    updateRequested = true;
  }
  sendUpdateStatus();
}

void handleSave() {
  if (!requireJson()) return;
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain")) || !doc.is<JsonObject>()) {
    server.send(400, "text/plain", "invalid JSON");
    return;
  }
  Settings changed = settings;
  if (const char *error = changed.fromJson(doc.as<JsonObjectConst>())) {
    server.send(400, "text/plain", error);
    return;
  }
  JsonDocument saved;
  changed.toJson(saved.to<JsonObject>());
  String text;
  serializeJson(saved, text);
  if (prefs.putString("settings", text) == 0) {
    server.send(500, "text/plain", "could not store settings");
    return;
  }
  bool newWeather = changed.lat != settings.lat || changed.lon != settings.lon || changed.celsius != settings.celsius;
  if (changed.tz != settings.tz) {
    setenv("TZ", changed.tz.c_str(), 1);
    tzset();
  }
  display->setBrightness8(changed.brightness);
  xSemaphoreTake(stateLock, portMAX_DELAY);
  settings = changed;
  if (newWeather) {
    weather.valid = false;
    weatherRequest++;
  }
  xSemaphoreGive(stateLock);
  redraw = true;
  Serial.println("settings: saved");
  sendSettings();
}

void startWebServer() {
  if (MDNS.begin("led-clock")) MDNS.addService("http", "tcp", 80);
  static const char *headers[] = {"Content-Type"};
  server.collectHeaders(headers, 1);
  server.on("/", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-cache");
    server.send_P(200, "text/html", indexHtml);
  });
  server.on("/timezones.json", HTTP_GET, [] { server.send_P(200, "application/json", timezonesJson); });
  server.on("/api/screen", HTTP_GET, [] {  // 64x32 pixels, RGB565, little-endian
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "application/octet-stream", (const char *)canvas.getBuffer(), 64 * 32 * 2);
  });
  server.on("/api/settings", HTTP_GET, sendSettings);
  server.on("/api/settings", HTTP_POST, handleSave);
  server.on("/api/update", HTTP_GET, sendUpdateStatus);
  server.on("/api/update", HTTP_POST, handleUpdateRequest);
  server.begin();
  Serial.printf("settings: http://led-clock.local or http://%s\n", WiFi.localIP().toString().c_str());
}

void setup() {
  Serial.begin(115200);
  Serial.printf("\nled-clock v%d\n", FW_VERSION);
  stateLock = xSemaphoreCreateMutex();

  HUB75_I2S_CFG cfg(64, 32, 1, pins);
  cfg.clkphase = false;    // this panel flickers on pixel edges with the default (true)
  cfg.double_buff = true;  // draw off-screen, then swap
  display = new MatrixPanel_I2S_DMA(cfg);
  if (!display->begin()) {
    Serial.println("Display init FAILED");
    while (true) delay(1000);
  }
  prefs.begin("clock");
  loadSettings();
  display->setBrightness8(settings.brightness);
  canvas.setTextWrap(false);

  char version[12] = "dev build";
  if (FW_VERSION > 0) snprintf(version, sizeof version, "v%d", FW_VERSION);
  showMessage("Clock", version);
  delay(2500);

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
  configTzTime(settings.tz.c_str(), "pool.ntp.org", "time.nist.gov");
  startWebServer();
  xTaskCreate(networkTask, "network", 16384, nullptr, 1, nullptr);
}

void loop() {
  server.handleClient();  // also during an update, so the page can show progress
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
  if (now > 1700000000 && (now != last || redraw)) {  // the time is known, and something changed
    redraw = false;
    if (last == 0) Serial.printf("time synced: %s", ctime(&now));
    last = now;
    tm t;
    localtime_r(&now, &t);
    drawClock(t, now);
  }
  delay(20);
}
