#pragma once
// Everything that decides what the panel shows. The simulator in
// tools/simulator runs this same code on a computer, so keep anything that
// needs the ESP32 itself (WiFi, storage, the panel) in main.cpp.
#include <Adafruit_GFX.h>
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Fonts/TomThumb.h>
#include <algorithm>
#include <time.h>
#include <vector>
#include "settings.h"
#include "sports.h"

const uint32_t STALE_AFTER = 60 * 60 * 1000;         // hide weather older than this
const uint32_t SCORES_STALE_AFTER = 15 * 60 * 1000;  // and scores older than this

struct Weather {
  bool valid = false;
  int temp = 0, high = 0, low = 0, code = 0;
  bool isDay = true;
  int sunrise = -1, sunset = -1;  // minutes after midnight, -1 if unknown
  uint32_t fetchedAt = 0;
};

GFXcanvas16 canvas(64, 32);  // everything is drawn here first, so the settings page can show it too
void present();              // then this puts it on the panel

// Shared between the main loop and networkTask, guarded by stateLock
SemaphoreHandle_t stateLock;
Weather weather;
Settings settings;
std::vector<Game> games;      // today's, in the order they are shown
uint32_t sportsRequest = 0;   // goes up when a settings change makes the games outdated
uint32_t weatherRequest = 0;  // goes up when a settings change makes the weather outdated

uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3; }

String weatherUrl(const Settings &s) {
  char url[400];
  snprintf(url, sizeof url,
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,weather_code,is_day"
           "&daily=temperature_2m_max,temperature_2m_min,sunrise,sunset&timezone=auto&forecast_days=1"
           "&temperature_unit=%s",
           s.lat, s.lon, s.celsius ? "celsius" : "fahrenheit");
  return String(url);
}

// "2026-12-29T06:50" -> 410
int minutesOfDay(const char *iso) {
  int hour, minute;
  if (!iso || sscanf(iso, "%*d-%*d-%*dT%d:%d", &hour, &minute) != 2) return -1;
  return hour * 60 + minute;
}

bool readWeather(JsonDocument &doc, Weather &w) {
  if (!doc["current"]["temperature_2m"].is<float>()) return false;
  w.valid = true;
  w.temp = lroundf(doc["current"]["temperature_2m"].as<float>());
  w.code = doc["current"]["weather_code"];
  w.isDay = doc["current"]["is_day"].as<int>() == 1;
  w.high = lroundf(doc["daily"]["temperature_2m_max"][0].as<float>());
  w.low = lroundf(doc["daily"]["temperature_2m_min"][0].as<float>());
  w.sunrise = minutesOfDay(doc["daily"]["sunrise"][0]);
  w.sunset = minutesOfDay(doc["daily"]["sunset"][0]);
  w.fetchedAt = millis();
  return true;
}

String scoreboardUrl(int league, int group, int32_t day) {
  char date[12], url[200];
  formatDay(day, date, sizeof date);
  int n = snprintf(url, sizeof url, "https://site.api.espn.com/apis/site/v2/sports/%s/scoreboard?limit=200&dates=%s",
                   LEAGUES[league].path, date);
  if (group) snprintf(url + n, sizeof url - n, "&groups=%d", group);
  return String(url);
}

bool isFollowed(const Game &g, const Settings &s) {
  for (int i = 0; i < s.followCount; i++) {
    const Follow &f = s.follows[i];
    if (f.league != g.league || f.group != g.group) continue;
    if (f.kind == Follow::CONFERENCE) return true;  // the download is only that conference
    if (f.kind == Follow::TOP25 && (g.home.rank || g.away.rank)) return true;
    if (f.kind == Follow::TEAM && (g.home.id == f.id || g.away.id == f.id)) return true;
  }
  return false;
}

void addGame(std::vector<Game> &list, const Game &g) {
  bool known = std::any_of(list.begin(), list.end(), [&](const Game &o) { return o.id == g.id; });
  if (!known && list.size() < 60) list.push_back(g);
}

// Live first, then upcoming, then finished
void sortGames(std::vector<Game> &list) {
  std::sort(list.begin(), list.end(), [](const Game &a, const Game &b) {
    if (a.phase != b.phase) return a.phase < b.phase;
    return a.start != b.start ? a.start < b.start : a.id < b.id;
  });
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

void drawTiny(int x, int y, const char *text, uint16_t color) {  // 3x5 letters
  canvas.setFont(&TomThumb);
  canvas.setTextColor(color);
  canvas.setCursor(x, y + 5);
  canvas.print(text);
  canvas.setFont(nullptr);
}

// One team's bar: rank, name, and score (or record before the game)
void drawTeam(int y, const Team &team, const Game &g, bool dim) {
  uint8_t r = team.color >> 16, gr = team.color >> 8, b = team.color;
  bool light = r * 3 + gr * 6 + b > 1500;  // dark text on light colors
  if (dim) {
    r /= 4, gr /= 4, b /= 4;
    light = false;
  }
  canvas.fillRect(0, y, 64, 10, rgb(r, gr, b));
  uint16_t text = light ? 0 : dim ? rgb(120, 120, 120) : rgb(255, 255, 255);
  char buf[8];
  if (team.rank) {
    snprintf(buf, sizeof buf, "%d", team.rank);
    drawTiny(team.rank < 10 ? 5 : 1, y + 3, buf, text);
  }
  canvas.setTextSize(1);
  canvas.setTextColor(text);
  canvas.setCursor(10, y + 2);
  canvas.print(team.abbr);
  if (g.phase == UPCOMING || (g.phase == FINISHED && g.period == 0)) {  // not started, or postponed
    drawTiny(64 - 4 * (int)strlen(team.record), y + 3, team.record, text);
    return;
  }
  snprintf(buf, sizeof buf, "%d", team.score);
  canvas.setCursor(64 - 6 * (int)strlen(buf), y + 2);
  canvas.print(buf);
  if (g.phase == LIVE && g.possession == team.id) {  // has the ball
    canvas.fillRect(38, y + 4, 4, 2, text);
    canvas.drawFastHLine(39, y + 3, 2, text);
    canvas.drawFastHLine(39, y + 6, 2, text);
  }
}

void drawGame(const Game &g, bool hour24) {
  canvas.fillScreen(0);
  bool over = g.phase == FINISHED;
  drawTeam(0, g.away, g, over && g.away.score < g.home.score);
  drawTeam(11, g.home, g, over && g.home.score < g.away.score);

  const int y = 24;
  char buf[24];
  bool waiting = g.phase == UPCOMING && !strstr(g.status, "POSTPONED") && !strstr(g.status, "CANCEL") && !strstr(g.status, "DELAY");
  canvas.setTextSize(1);
  if (waiting) {
    uint16_t color = rgb(0, 160, 255);
    canvas.setTextColor(color);
    canvas.setCursor(1, y);
    if (!g.timeKnown) {
      canvas.print("TBD");
    } else {
      tm t;
      localtime_r(&g.start, &t);
      int hour = hour24 ? t.tm_hour : (t.tm_hour + 11) % 12 + 1;
      snprintf(buf, sizeof buf, hour24 ? "%02d:%02d" : "%d:%02d", hour, t.tm_min);
      canvas.print(buf);
      if (!hour24) drawTiny(canvas.getCursorX() + 1, y + 2, t.tm_hour < 12 ? "AM" : "PM", color);
    }
    drawTiny(64 - 4 * (int)strlen(g.network), y + 2, g.network, rgb(150, 150, 160));
    return;
  }
  statusText(g, buf, sizeof buf);
  canvas.setTextColor(g.phase == LIVE ? rgb(255, 200, 0) : rgb(170, 170, 180));
  bool downs = g.phase == LIVE && g.down >= 1 && g.down <= 4 && strlen(buf) <= 8 && !strstr(g.status, "HALFTIME") && !strstr(g.status, "END_PERIOD");
  if (!downs) {
    canvas.setCursor((64 - 6 * (int)strlen(buf) + 1) / 2, y);
    canvas.print(buf);
  } else {  // a narrower space, to leave room for down and distance
    canvas.setCursor(0, y);
    for (const char *c = buf; *c; c++) {
      if (*c == ' ') canvas.setCursor(canvas.getCursorX() + 3, y);
      else canvas.print(String(*c));
    }
    if (g.goalToGo) snprintf(buf, sizeof buf, "%d-GL", g.down);  // a tiny G alone looks like a 6
    else snprintf(buf, sizeof buf, "%d-%d", g.down, g.distance);
    drawTiny(64 - 4 * (int)strlen(buf), y + 2, buf, rgb(255, 255, 255));
  }
}

// Shows the clock, or in sports mode takes turns between today's games
void drawScreen(const tm &t, time_t now) {
  static uint32_t switchedAt = 0;
  static size_t slot = 0;
  Game game;
  bool showGame = false, hour24;
  xSemaphoreTake(stateLock, portMAX_DELAY);
  hour24 = settings.hour24;
  if (settings.sports) {
    std::vector<const Game *> shown;
    for (const Game &g : games) {
      if (g.day == sportsDay(now) && millis() - g.fetchedAt < SCORES_STALE_AFTER) shown.push_back(&g);
    }
    size_t slots = shown.size() + (settings.sportsClock ? 1 : 0);
    if (millis() - switchedAt >= settings.gameSeconds * 1000 - 100) {
      switchedAt = millis();
      slot++;
    }
    if (slot >= slots) slot = 0;
    if (slot < shown.size()) {
      game = *shown[slot];
      showGame = true;
    }
  }
  xSemaphoreGive(stateLock);
  if (!showGame) return drawClock(t, now);
  drawGame(game, hour24);
  present();
}
