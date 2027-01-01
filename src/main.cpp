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
#include <algorithm>
#include <time.h>
#include <vector>
#include "controls.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "sound.h"
#include "wheel.h"
#endif
#if __has_include("secrets.h")
#include "secrets.h"  // local builds only; released firmware uses the saved details
#endif

const uint32_t WEATHER_INTERVAL = 10 * 60 * 1000;  // ms
const uint32_t SPORTS_INTERVAL = 5 * 60 * 1000;     // with no game on
const uint32_t LIVE_INTERVAL = 30 * 1000;          // during games
const uint32_t RETRY_INTERVAL = 30 * 1000;
const uint32_t UPDATE_INTERVAL = 15 * 60 * 1000;
const uint32_t HEALTH_TIMEOUT = 10 * 60 * 1000;    // undo an update that can't get online

// Green and blue are swapped in both sets of pins: this panel shows them reversed.
// Each board installs only its own file from a release (see release.yml).
#if CONFIG_IDF_TARGET_ESP32S3
#define UPDATE_FILE "firmware-s3.bin"
HUB75_I2S_CFG::i2s_pins pins = {  // the board's own HUB75 connector
  5, 6, 4,            // R1, G1, B1
  15, 17, 7,          // R2, G2, B2
  8, 18, 10, 9, -1,   // A, B, C, D, E (E is 16, unused on 64x32)
  11, 13, 12          // LAT, OE, CLK
};
#else
#define UPDATE_FILE "firmware.bin"
HUB75_I2S_CFG::i2s_pins pins = {  // labels on 30-pin DevKits: GPIO 17 = TX2, GPIO 16 = RX2
  25, 27, 26,         // R1, G1, B1
  14, 13, 12,         // R2, G2, B2
  23, 19, 5, 17, -1,  // A, B, C, D, E (E unused on 64x32)
  4, 15, 16           // LAT, OE, CLK
};
#endif

MatrixPanel_I2S_DMA *display = nullptr;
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

extern const char indexHtml[] asm("_binary_web_index_html_start");
extern const char teamsJson[] asm("_binary_web_teams_json_start");
extern const char timezonesJson[] asm("_binary_web_timezones_json_start");

bool fetchWeather() {
  xSemaphoreTake(stateLock, portMAX_DELAY);
  uint32_t request = weatherRequest;
  String url = weatherUrl(settings);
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
  Weather w;
  if (err || !readWeather(doc, w)) {
    Serial.printf("weather: bad response (%s)\n", err.c_str());
    return false;
  }
  xSemaphoreTake(stateLock, portMAX_DELAY);
  if (request == weatherRequest) weather = w;  // else settings changed meanwhile
  xSemaphoreGive(stateLock);
  Serial.printf("weather: %d high %d low %d code %d\n", w.temp, w.high, w.low, w.code);
  return true;
}

// Buffers a download, because reading it one byte at a time is slow
class DownloadReader {
 public:
  explicit DownloadReader(NetworkClient &client) : client(client) {}
  int read() {
    if (pushed >= 0) {
      int c = pushed;
      pushed = -1;
      return c;
    }
    if (pos == size && !fill()) return -1;
    return buffer[pos++];
  }
  size_t readBytes(char *to, size_t length) {
    size_t n = 0;
    for (int c; n < length && (c = read()) >= 0;) to[n++] = c;
    return n;
  }
  void unread(int c) { pushed = c; }

 private:
  bool fill() {
    for (uint32_t started = millis(); millis() - started < 10000; delay(2)) {
      int n = client.available() ? client.read(buffer, sizeof buffer) : 0;
      if (n > 0) {
        pos = 0;
        size = n;
        return true;
      }
      if (!client.connected() && !client.available()) return false;
    }
    return false;
  }
  NetworkClient &client;
  uint8_t buffer[1024];
  size_t pos = 0, size = 0;
  int pushed = -1;
};

// Adds the followed games from one scoreboard to found
bool fetchScoreboard(int league, int group, int32_t day, const Settings &s, std::vector<Game> &found) {
  String url = scoreboardUrl(league, group, day);
  WiFiClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  http.useHTTP10(true);  // so the reply isn't split into chunks
  http.setTimeout(10000);
  if (!http.begin(client, url)) return false;
  int status = http.GET();
  bool ok = false;
  if (status == 200) {
    DownloadReader reader(client);
    ok = readScoreboard(reader, [&](Game &g) {
      g.league = league;
      g.group = group;
      g.day = day;
      g.fetchedAt = millis();
      if (isFollowed(g, s)) addGame(found, g);
    });
  }
  http.end();
  if (!ok) Serial.printf("sports: %s group %d failed, HTTP %d\n", LEAGUES[league].key, group, status);
  return ok;
}

// Updates the fouls and baskets of the basketball games that have waited longest
void fetchFouls(std::vector<Game> list, uint32_t request) {
  for (int i = 0; i < FOULS_PER_UPDATE; i++) {
    Game *next = nextForFouls(list);
    if (!next || (next->foulsTriedAt && millis() - next->foulsTriedAt < LIVE_INTERVAL)) return;  // all done
    WiFiClientSecure client;
    client.useBuiltinCACertBundle();
    HTTPClient http;
    http.useHTTP10(true);
    http.setTimeout(10000);
    bool ok = false;
    std::vector<Basket> baskets;
    if (http.begin(client, summaryUrl(*next)) && http.GET() == 200) {
      DownloadReader reader(client);
      ok = readPlays(reader, *next, baskets);
    }
    http.end();
    playsRead(*next, ok, baskets);
    if (!ok) Serial.printf("sports: no plays for game %u\n", (unsigned)next->id);
    xSemaphoreTake(stateLock, portMAX_DELAY);
    bool current = request == sportsRequest;
    if (current) {
      keepFouls(list, games);
      addBaskets(*next, baskets, celebrations);
    }
    xSemaphoreGive(stateLock);
    if (!current) return;
  }
}

// Updates the games and returns how long to wait before the next time
uint32_t fetchSports() {
  xSemaphoreTake(stateLock, portMAX_DELAY);
  uint32_t request = sportsRequest;
  Settings s = settings;
  std::vector<Game> old = games;
  xSemaphoreGive(stateLock);

  uint32_t started = millis();
  int32_t day = sportsDay(time(nullptr));
  std::vector<Game> found;
  bool ok = true;
  for (int i = 0; s.sports && i < s.followCount; i++) {
    const Follow &f = s.follows[i];
    bool done = false;
    for (int j = 0; j < i; j++) done |= s.follows[j].league == f.league && s.follows[j].group == f.group;
    if (done || fetchScoreboard(f.league, f.group, day, s, found)) continue;
    ok = false;  // keep what we had for these
    for (const Game &g : old) {
      if (g.league == f.league && g.group == f.group && g.day == day && isFollowed(g, s)) addGame(found, g);
    }
  }
  sortGames(found);
  keepFouls(old, found);
  time_t now = time(nullptr);
  bool active = std::any_of(found.begin(), found.end(), [&](const Game &g) {
    return g.phase == LIVE || (g.phase == UPCOMING && g.start - now < 600);
  });

  xSemaphoreTake(stateLock, portMAX_DELAY);
  bool current = request == sportsRequest;
  if (current) {
    findScores(games, found, celebrations);
    games = found;
  }
  xSemaphoreGive(stateLock);
  if (current) fetchFouls(found, request);
  uint32_t took = millis() - started;
  if (s.sports) Serial.printf("sports: %u games in %u ms, %u bytes free\n", (unsigned)found.size(), (unsigned)took, (unsigned)ESP.getFreeHeap());
  if (!current) return 0;
  // Big downloads are spaced out so they don't run back to back
  return !ok || active ? std::max(LIVE_INTERVAL, took * 3) : SPORTS_INTERVAL;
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
  String url = "https://github.com/" UPDATE_REPO "/releases/download/v" + String(version) + "/" UPDATE_FILE;
  if (httpUpdate.update(client, url) == HTTP_UPDATE_OK) {
    prefs.putInt("trying", version);
    if (screenOff) prefs.putBool("off", true);  // don't light up after the restart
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
  uint32_t nextSports = 0, lastSportsRequest = 0;
  for (;;) {
    uint32_t now = millis();
    // Checking certificates needs the right date
    bool online = WiFi.status() == WL_CONNECTED && time(nullptr) > 1700000000;
    uint32_t request = weatherRequest;
    if (online && (request != lastRequest || (int32_t)(now - nextWeather) >= 0)) {
      lastRequest = request;
      nextWeather = now + (fetchWeather() ? WEATHER_INTERVAL : RETRY_INTERVAL);
    }
    uint32_t wanted = sportsRequest;
    if (online && (wanted != lastSportsRequest || (int32_t)(now - nextSports) >= 0)) {
      lastSportsRequest = wanted;
      uint32_t wait = fetchSports();
      nextSports = millis() + wait;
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
  if (screenOff) display->clearScreen();
  else display->drawRGBBitmap(0, 0, canvas.getBuffer(), canvas.width(), canvas.height());
  display->flipDMABuffer();
}

void applyBrightness() {
  static int applied = -1;
  time_t now = time(nullptr);
  tm t;
  localtime_r(&now, &t);
  int wanted = panelBrightness(t);
  if (wanted != applied) display->setBrightness8(applied = wanted);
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
#if CONFIG_IDF_TARGET_ESP32S3
  doc["speaker"] = true;
#endif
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

void startUpdateCheck() {
  if (FW_VERSION > 0 && updateState != UPDATE_CHECKING && updateState != UPDATE_INSTALLING) {
    updateState = UPDATE_CHECKING;
    updateRequested = true;
  }
}

void handleUpdateRequest() {
  if (!requireJson()) return;
  startUpdateCheck();
  sendUpdateStatus();
}

// For the wheel's menu
void updateSummary(char *buf, size_t size) {
  if (FW_VERSION == 0) copyText(buf, size, "DEV");
  else if (updateState == UPDATE_CHECKING) copyText(buf, size, "CHECKING");
  else if (updateState == UPDATE_FAILED) copyText(buf, size, "FAILED");
  else if (updateState == UPDATE_SKIPPED) copyText(buf, size, "SKIPPED");
  else snprintf(buf, size, updateState == UPDATE_CURRENT ? "V%d OK" : "V%d", FW_VERSION);
}

void clockAddress(char *buf, size_t size) {
  if (WiFi.status() == WL_CONNECTED) copyText(buf, size, WiFi.localIP().toString().c_str());
  else copyText(buf, size, "NO WIFI");
}

bool storeSettings(const Settings &s) {
  JsonDocument doc;
  s.toJson(doc.to<JsonObject>());
  String text;
  serializeJson(doc, text);
  if (prefs.putString("settings", text) == 0) return false;
  unsavedSince = 0;
  return true;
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
  if (!storeSettings(changed)) {
    server.send(500, "text/plain", "could not store settings");
    return;
  }
  applySettings(changed);
  redraw = true;
  Serial.println("settings: saved");
  sendSettings();
}

#if CONFIG_IDF_TARGET_ESP32S3
void startScoreSound(Celebration::Kind kind, int volume) {
  const char *error = playSound(kind, volume);
  Serial.printf("sound: %s\n", error ? error : CELEBRATION_STYLES[kind].text);
}

void handleTestSound() {
  if (!requireJson()) return;
  JsonDocument doc;
  deserializeJson(doc, server.arg("plain"));
  int kind = doc["kind"] | -1;  // a Celebration::Kind
  if (kind < 0 || kind >= CELEBRATION_KINDS) return server.send(400, "text/plain", "unknown sound");
  const char *error = playSound((Celebration::Kind)kind, settings.volume);
  if (error) server.send(500, "text/plain", error);
  else server.send(200, "application/json", "{}");
}
#else
void startScoreSound(Celebration::Kind, int) {}
#endif

void startWebServer() {
  if (MDNS.begin("led-clock")) MDNS.addService("http", "tcp", 80);
  static const char *headers[] = {"Content-Type"};
  server.collectHeaders(headers, 1);
  server.on("/", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-cache");
    server.send_P(200, "text/html", indexHtml);
  });
  server.on("/teams.json", HTTP_GET, [] { server.send_P(200, "application/json", teamsJson); });
  server.on("/timezones.json", HTTP_GET, [] { server.send_P(200, "application/json", timezonesJson); });
  server.on("/api/screen", HTTP_GET, [] {  // 64x32 pixels, RGB565, little-endian
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "application/octet-stream", (const char *)canvas.getBuffer(), 64 * 32 * 2);
  });
  server.on("/api/settings", HTTP_GET, sendSettings);
  server.on("/api/settings", HTTP_POST, handleSave);
  server.on("/api/update", HTTP_GET, sendUpdateStatus);
  server.on("/api/update", HTTP_POST, handleUpdateRequest);
#if CONFIG_IDF_TARGET_ESP32S3
  server.on("/api/sound", HTTP_POST, handleTestSound);
#endif
  server.begin();
  Serial.printf("settings: http://led-clock.local or http://%s\n", WiFi.localIP().toString().c_str());
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);  // don't wait for a computer to read the log
#endif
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
  if (prefs.getBool("off")) {
    screenOff = true;
    prefs.remove("off");
  }
  loadSettings();
  applyBrightness();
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
#if CONFIG_IDF_TARGET_ESP32S3
  startWheel();
#endif
  xTaskCreate(networkTask, "network", 16384, nullptr, 1, nullptr);
}

void loop() {
  server.handleClient();  // also during an update, so the page can show progress
#if CONFIG_IDF_TARGET_ESP32S3
  for (WheelEvent event; wheelEvents && xQueueReceive(wheelEvents, &event, 0) == pdTRUE;) {
    Serial.printf("wheel: %s\n", WHEEL_EVENTS[event]);
    time_t now = time(nullptr);
    tm t;
    if (now > 1700000000) handleWheel(event, *localtime_r(&now, &t), now);
    redraw = true;
  }
#endif
  // Changes made with the wheel, once it's been still for a bit
  if (unsavedSince && millis() - unsavedSince > 2000 && !storeSettings(settings)) {
    Serial.println("settings: could not be stored");
    unsavedSince = millis();
  }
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
  static bool animating = false;
  time_t now = time(nullptr);
  if (now > 1700000000 && (now != last || redraw || animating)) {  // the time is known, and something changed
    redraw = false;
    if (last == 0) Serial.printf("time synced: %s", ctime(&now));
    last = now;
    tm t;
    localtime_r(&now, &t);
    applyBrightness();
    animating = showScreen(t, now);
  }
  delay(20);
}
