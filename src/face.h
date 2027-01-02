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
const uint32_t FOULS_STALE_AFTER = 5 * 60 * 1000;    // and fouls older than this
const int FOULS_PER_UPDATE = 4;                      // games; these are big downloads

const uint32_t BASKET_AGE = 2 * 60 * 1000;           // baskets wait this long for their game's turn
const int BASKETS_PER_GAME = 3;                      // the newest ones, so a game isn't hidden for long
const uint32_t SCORE_NEWS_AGE = 5 * 60 * 1000;       // don't celebrate scores that could be older than this

// A score to celebrate with an animation. Football and home runs interrupt
// whatever is on the panel. Baskets are too frequent for that, so they wait until their game is on.
struct Celebration {
  enum Kind { TOUCHDOWN, EXTRA_POINT, TWO_POINTS, FIELD_GOAL, FREE_THROW, TWO_POINTER, THREE_POINTER, HOME_RUN, GRAND_SLAM };
  Kind kind;
  uint32_t game;
  int league;
  Team team;  // with its score right after this
  int count = 1;  // free throws in a row
  uint32_t at = 0;  // millis()

  bool isBasket() const { return kind >= FREE_THROW && kind <= THREE_POINTER; }
  bool isHomeRun() const { return kind == HOME_RUN || kind == GRAND_SLAM; }
};

// Its words, and when the points go up and it ends, in ms
struct CelebrationStyle { const char *text; uint32_t action, total; };
const CelebrationStyle CELEBRATION_STYLES[] = {  // in the order of Celebration::Kind
  {"TOUCHDOWN", 1700, 5000},
  {"PAT GOOD", 1000, 2800},
  {"2 POINTS", 1000, 2800},
  {"FIELD GOAL", 1500, 4200},
  {"FREE THROW", 900, 2300},
  {"2 POINTS", 900, 2300},
  {"3 POINTER", 1300, 3400},
  {"HOME RUN", 1700, 5000},
  {"GRAND SLAM", 1700, 5800},
};
const int CELEBRATION_KINDS = sizeof CELEBRATION_STYLES / sizeof CELEBRATION_STYLES[0];
const float SHOT_ARRIVES = 0.78f;  // when the ball reaches the rim, as a part of the action
const float BAT_HITS = 0.25f;      // and when the bat meets the ball

struct Weather {
  bool valid = false;
  int temp = 0, high = 0, low = 0, code = 0;
  bool isDay = true;
  int sunrise = -1, sunset = -1;  // minutes after midnight, -1 if unknown
  uint32_t fetchedAt = 0;
};

GFXcanvas16 canvas(64, 32);  // everything is drawn here first, so the settings page can show it too
void present();              // then this puts it on the panel
void startScoreSound(Celebration::Kind kind, int volume);  // does nothing without a speaker

// Shared between the main loop and networkTask, guarded by stateLock
SemaphoreHandle_t stateLock;
Weather weather;
Settings settings;
std::vector<Game> games;      // today's, in the order they are shown
std::vector<Celebration> celebrations;  // waiting to be shown, oldest first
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
    if (f.kind == Follow::CONFERENCE) return true;  // the download is only that conference, or the whole league
    if (f.kind == Follow::TOP25 && (g.home.rank || g.away.rank)) return true;
    if (f.kind == Follow::PLAYOFF && (LEAGUES[g.league].pro ? g.postseason : g.playoff)) return true;
    if (f.kind == Follow::TEAM && (g.home.id == f.id || g.away.id == f.id)) return true;
  }
  return false;
}

void addGame(std::vector<Game> &list, const Game &g) {
  bool known = std::any_of(list.begin(), list.end(), [&](const Game &o) { return o.id == g.id; });
  if (!known && list.size() < 60) list.push_back(g);
}

String summaryUrl(const Game &g) {
  char url[160];
  snprintf(url, sizeof url, "https://site.api.espn.com/apis/site/v2/sports/%s/summary?event=%u", LEAGUES[g.league].path, (unsigned)g.id);
  return String(url);
}

// Scoreboards don't include plays, so carry over what we had
void keepFouls(const std::vector<Game> &old, std::vector<Game> &list) {
  for (Game &g : list) {
    for (const Game &o : old) {
      if (o.id != g.id) continue;
      g.awayFouls = o.awayFouls;
      g.homeFouls = o.homeFouls;
      g.awayLateFouls = o.awayLateFouls;
      g.homeLateFouls = o.homeLateFouls;
      g.foulPeriod = o.foulPeriod;
      g.foulsAt = o.foulsAt;
      g.foulsTriedAt = o.foulsTriedAt;
      g.playsPoints = o.playsPoints;
      g.runsAt = o.runsAt;
    }
  }
}

// Baseball's plays are only read after a team scores, to see if it was a home
// run. Notes when that is, given the game's last update, or nullptr if it's new.
void findRuns(const Game *old, Game &g) {
  int total = g.away.score + g.home.score, before = old ? old->away.score + old->home.score : 0;
  if (!old || old->phase != LIVE || g.fetchedAt - old->fetchedAt >= SCORE_NEWS_AGE) {
    g.playsPoints = total;  // these could be old
  } else if (total > before) {
    if (g.playsPoints < before && g.fetchedAt - g.runsAt >= SCORE_NEWS_AGE) g.playsPoints = before;  // gave up on those
    g.runsAt = g.fetchedAt;
  }
}

// Finds the football scores between two updates. Only the totals are compared,
// so a touchdown and its extra point often arrive together as 7.
void findScores(const std::vector<Game> &old, std::vector<Game> &list, std::vector<Celebration> &out) {
  for (Game &g : list) {
    if (isBaseball(g)) {
      auto last = std::find_if(old.begin(), old.end(), [&](const Game &o) { return o.id == g.id; });
      findRuns(last == old.end() ? nullptr : &*last, g);
      continue;
    }
    g.awayBest = g.away.score;
    g.homeBest = g.home.score;
    for (const Game &o : old) {
      if (o.id != g.id || isBasketball(g)) continue;
      g.touchdownBy = o.touchdownBy;
      bool recent = o.phase == LIVE && g.fetchedAt - o.fetchedAt < SCORE_NEWS_AGE;
      for (int i = 0; i < 2; i++) {
        const Team &before = i ? o.home : o.away, &team = i ? g.home : g.away;
        int best = i ? o.homeBest : o.awayBest, points = team.score - before.score;
        (i ? g.homeBest : g.awayBest) = std::max(best, team.score);
        // The feed sometimes steps back for a moment, so don't repeat a score already seen
        if (points <= 0 || team.score <= best) continue;
        auto add = [&](Celebration::Kind kind, int score) {
          if (!recent || out.size() >= 24) return;
          out.push_back({kind, g.id, g.league, team});
          out.back().team.score = score;
        };
        bool afterTouchdown = g.touchdownBy == team.id;
        g.touchdownBy = points == 6 ? team.id : 0;
        if (points >= 6 && points <= 8) add(Celebration::TOUCHDOWN, before.score + 6);
        if (points == 7 || points == 1) add(Celebration::EXTRA_POINT, team.score);
        if (points == 8 || (points == 2 && afterTouchdown)) add(Celebration::TWO_POINTS, team.score);  // else a safety
        if (points == 3) add(Celebration::FIELD_GOAL, team.score);
      }
    }
  }
}

// Call after trying to read a game's plays, with the baskets or home runs that were new
void playsRead(Game &g, bool ok, std::vector<Shot> &shots) {
  uint32_t now = millis();
  if (isBasketball(g) && (!g.foulsAt || now - g.foulsAt > SCORE_NEWS_AGE)) shots.clear();  // could be old
  g.foulsTriedAt = now;
  if (ok) g.foulsAt = now;
}

void addShots(const Game &g, const std::vector<Shot> &shots, std::vector<Celebration> &out) {
  for (const Shot &b : shots) {
    if (isBaseball(g)) {
      if (out.size() >= 24) return;
      out.push_back({b.value >= 4 ? Celebration::GRAND_SLAM : Celebration::HOME_RUN, g.id, g.league, b.home ? g.home : g.away});
      out.back().team.score = b.score;
      continue;
    }
    auto mine = [&](const Celebration &c) { return c.isBasket() && c.game == g.id; };
    if (std::count_if(out.begin(), out.end(), mine) >= BASKETS_PER_GAME) out.erase(std::find_if(out.begin(), out.end(), mine));
    if (out.size() >= 16) return;
    static const Celebration::Kind KINDS[] = {Celebration::FREE_THROW, Celebration::TWO_POINTER, Celebration::THREE_POINTER};
    out.push_back({KINDS[b.value - 1], g.id, g.league, b.home ? g.home : g.away, b.count, (uint32_t)millis()});
    out.back().team.score = b.score;
  }
}

// The game that has waited longest for its plays. A finished basketball game
// needs them once more, for the last baskets. Baseball needs them after a team
// scores, until they include those runs.
Game *nextForFouls(std::vector<Game> &list) {
  Game *next = nullptr;
  uint32_t now = millis(), longest = 0;
  for (Game &g : list) {
    bool lastBaskets = g.phase == FINISHED && g.playsPoints >= 0 && g.playsPoints < g.away.score + g.home.score;
    bool runs = g.runsAt && now - g.runsAt < SCORE_NEWS_AGE && g.playsPoints < g.away.score + g.home.score;
    if (isBaseball(g) ? !runs : !isBasketball(g) || (g.phase != LIVE && !lastBaskets)) continue;
    uint32_t waited = g.foulsTriedAt ? now - g.foulsTriedAt : UINT32_MAX;
    if (waited > longest) {
      next = &g;
      longest = waited;
    }
  }
  return next;
}

// Live first, then upcoming, then finished
void sortGames(std::vector<Game> &list) {
  std::sort(list.begin(), list.end(), [](const Game &a, const Game &b) {
    if (a.phase != b.phase) return a.phase < b.phase;
    return a.start != b.start ? a.start < b.start : a.id < b.id;
  });
}

// After a change to the dimming, show it for a moment so it can be judged by day
uint32_t dimPreviewAt = 0;  // millis(), 0 for never
void previewDimming(const Settings &before, const Settings &after) {
  if (!after.dimAtNight) dimPreviewAt = 0;
  else if (!before.dimAtNight || before.nightBrightness != after.nightBrightness) dimPreviewAt = millis();
}

// Whether it's dimmed for the night. Old weather is fine here, since sunset
// barely moves from day to day. Without any, it isn't dimmed.
bool dimmedNow(const tm &t) {
  xSemaphoreTake(stateLock, portMAX_DELAY);
  Weather w = weather;
  xSemaphoreGive(stateLock);
  if (!settings.dimAtNight || !w.valid || w.sunrise < 0 || w.sunset < 0) return false;
  int minute = t.tm_hour * 60 + t.tm_min;
  return w.sunrise < w.sunset ? minute < w.sunrise || minute >= w.sunset
                              : minute >= w.sunset && minute < w.sunrise;  // sunset after midnight
}

// How bright the panel should be now, 0-255
int panelBrightness(const tm &t) {
  bool preview = settings.dimAtNight && dimPreviewAt && millis() - dimPreviewAt < 5000;
  int full = settings.brightness;
  return preview || dimmedNow(t) ? std::max(1, full * settings.nightBrightness / 100) : full;
}

// Switches to changed settings, and has anything they make outdated downloaded again
void applySettings(const Settings &changed) {
  bool newWeather = changed.lat != settings.lat || changed.lon != settings.lon || changed.celsius != settings.celsius;
  bool newSports = changed.sports != settings.sports || changed.followCount != settings.followCount;
  for (int i = 0; i < changed.followCount && !newSports; i++) {
    const Follow &a = changed.follows[i], &b = settings.follows[i];
    newSports = a.league != b.league || a.kind != b.kind || a.id != b.id || a.group != b.group;
  }
  if (changed.tz != settings.tz) {
    setenv("TZ", changed.tz.c_str(), 1);
    tzset();
  }
  previewDimming(settings, changed);
  xSemaphoreTake(stateLock, portMAX_DELAY);
  settings = changed;
  if (newWeather) {
    weather.valid = false;
    weatherRequest++;
  }
  if (newSports) sportsRequest++;
  xSemaphoreGive(stateLock);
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
}

void drawTiny(int x, int y, const char *text, uint16_t color) {  // 3x5 letters
  canvas.setFont(&TomThumb);
  canvas.setTextColor(color);
  canvas.setCursor(x, y + 5);
  canvas.print(text);
  canvas.setFont(nullptr);
}

// One team's bar: rank, name, and score (or record if it wasn't played)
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
}

// Bright enough to read on black: dark team colors are made lighter
uint16_t textColor(const Team &team) {
  uint32_t c = team.color;
  auto brightest = [](uint32_t c) { return std::max({c >> 16 & 255, c >> 8 & 255, c & 255}); };
  if (brightest(c) < 48) c = team.altColor;  // black would only turn grey
  int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255, top = brightest(c);
  if (top < 48) return rgb(255, 255, 255);
  r = r * 255 / top, g = g * 255 / top, b = b * 255 / top;
  int light = (r * 3 + g * 6 + b) / 10;
  if (light < 90) {  // deep blues and purples look dim even at full power
    int add = 90 - light;
    r = std::min(255, r + add), g = std::min(255, g + add), b = std::min(255, b + add);
  }
  return rgb(r, g, b);
}

// Made by tools/make_logos.py, which explains the format. College baseball has
// its own team ids, so the file starts with the school each of them belongs to.
extern const uint8_t logosStart[] asm("_binary_src_logos_bin_start");
extern const uint8_t logosEnd[] asm("_binary_src_logos_bin_end");
const int LOGO_W = 26, LOGO_H = 18;
const int LOGO_BYTES = 4 + 32 + LOGO_W * LOGO_H / 2;

void drawLogo(int x, int y, int league, const Team &team) {
  int id = LEAGUES[league].logos + team.id;
  auto number = [](const uint8_t *at) { return at[0] | at[1] << 8 | at[2] << 16 | at[3] << 24; };
  const uint8_t *logos = logosStart + 4 + number(logosStart) * 8;
  for (const uint8_t *pair = logosStart + 4; pair < logos; pair += 8) {
    if (number(pair) == id) {
      id = number(pair + 4);
      break;
    }
  }
  for (const uint8_t *logo = logos; logo + LOGO_BYTES <= logosEnd; logo += LOGO_BYTES) {
    if (number(logo) != id) continue;
    for (int i = 0; i < LOGO_W * LOGO_H; i++) {
      int color = i % 2 ? logo[36 + i / 2] & 15 : logo[36 + i / 2] >> 4;
      canvas.drawPixel(x + i % LOGO_W, y + i / LOGO_W, logo[4 + color * 2] | logo[5 + color * 2] << 8);
    }
    return;
  }
  // Small colleges have no logo here, so show a badge with their initial
  canvas.fillCircle(x + LOGO_W / 2, y + LOGO_H / 2, 8, textColor(team));
  canvas.setTextSize(1);
  canvas.setTextColor(0);
  canvas.setCursor(x + LOGO_W / 2 - 2, y + LOGO_H / 2 - 3);
  canvas.print(String(team.abbr[0]));
}

int tinyWidth(const char *text) {
  int width = -1;
  for (; *text; text++) width += *text == ' ' || *text == ':' || *text == '.' ? 2 : *text == '&' ? 6 : 4;
  return width;
}

// Like drawTiny, with narrow spaces and a clearer "&" and "N"
void drawLabel(int x, int y, const char *text, uint16_t color) {
  for (; *text; text++) {
    char letter[2] = {*text, 0};
    if (*text == ' ') x += 2;
    else if (*text == '.') {
      canvas.drawPixel(x, y + 4, color);
      x += 2;
    }
    else if (*text == ':') {
      canvas.drawPixel(x, y + 1, color);
      canvas.drawPixel(x, y + 3, color);
      x += 2;
    } else if (*text == '&') {
      static const uint8_t rows[] = {0b01100, 0b10000, 0b01101, 0b10010, 0b01101};
      for (int i = 0; i < 25; i++) {
        if (rows[i / 5] >> (4 - i % 5) & 1) canvas.drawPixel(x + i % 5, y + i / 5, color);
      }
      x += 6;
    } else if (*text == 'N') {  // the font's own looks like an H
      canvas.drawFastHLine(x, y, 2, color);
      canvas.drawFastVLine(x, y, 5, color);
      canvas.drawFastVLine(x + 2, y + 1, 4, color);
      x += 4;
    } else {
      drawTiny(x, y, letter, color);
      x += 4;
    }
  }
}

bool isWaiting(const Game &g) {
  return g.phase == UPCOMING && !strstr(g.status, "POSTPONED") && !strstr(g.status, "CANCEL") && !strstr(g.status, "DELAY");
}

// Before the game: both logos and names, then the day, time and channel
void drawUpcoming(const Game &g, bool hour24) {
  const Team *teams[] = {&g.away, &g.home};
  for (int i = 0; i < 2; i++) {
    const Team &team = *teams[i];
    int middle = i ? 50 : 13;
    drawLogo(i ? 38 : 0, 0, g.league, team);
    char rank[4] = "";
    if (team.rank) snprintf(rank, sizeof rank, "%d", team.rank);
    int nameWidth = strlen(team.abbr) * 6 - 1;
    int rankWidth = team.rank ? tinyWidth(rank) + 2 : 0;
    int width = rankWidth + nameWidth;
    int x = constrain(middle - width / 2, i ? 32 : 0, (i ? 64 : 32) - width);
    if (team.rank) drawTiny(x, 21, rank, rgb(170, 170, 180));
    canvas.setTextSize(1);
    canvas.setTextColor(textColor(team));
    canvas.setCursor(x + rankWidth, 19);
    canvas.print(team.abbr);
  }
  drawTiny(29, 7, "VS", rgb(255, 255, 255));

  char when[24], line[32];
  tm t;
  localtime_r(&g.start, &t);
  strftime(when, sizeof when, "%a ", &t);
  for (char *c = when; *c; c++) *c = toupper((unsigned char)*c);
  size_t n = strlen(when);
  if (!g.timeKnown) snprintf(when + n, sizeof when - n, "TBD");
  else if (hour24) snprintf(when + n, sizeof when - n, "%02d:%02d", t.tm_hour, t.tm_min);
  else snprintf(when + n, sizeof when - n, "%d:%02d%s", (t.tm_hour + 11) % 12 + 1, t.tm_min, t.tm_hour < 12 ? "A" : "P");
  snprintf(line, sizeof line, "%s %s", when, g.network);
  bool both = g.network[0] && tinyWidth(line) <= 64;
  int x = (64 - tinyWidth(both ? line : when)) / 2;
  drawLabel(x, 27, when, rgb(255, 255, 255));
  if (both) drawLabel(x + tinyWidth(when) + 3, 27, g.network, rgb(150, 150, 160));
}

// The field, two yards per pixel. The away team defends the left end, so it
// moves right and the home team moves left.
void drawField(const Game &g, bool showBall) {
  const int left = 7, y = 30;
  uint16_t white = rgb(255, 255, 255), yellow = rgb(255, 200, 0);
  canvas.fillRect(left, y, 50, 2, rgb(0, 150, 50));
  canvas.fillRect(1, y, 5, 2, textColor(g.away));
  canvas.fillRect(58, y, 5, 2, textColor(g.home));
  canvas.drawFastVLine(6, y, 2, white);  // goal lines
  canvas.drawFastVLine(57, y, 2, white);
  for (int x : {1, 58}) {  // goalposts
    canvas.drawFastVLine(x, 23, 4, yellow);
    canvas.drawFastVLine(x + 4, 23, 4, yellow);
    canvas.drawFastHLine(x, 26, 5, yellow);
    canvas.drawFastVLine(x + 2, 27, 3, yellow);
  }
  if (!showBall || g.ball < 0) return;

  bool awayBall = g.possession == g.away.id, homeBall = g.possession == g.home.id;
  int x = left + constrain(g.ball / 2, 0, 49);
  if ((awayBall || homeBall) && g.down >= 1 && g.down <= 4 && !g.goalToGo) {  // line to gain
    int target = g.ball + (awayBall ? g.distance : -g.distance);
    if (target > 0 && target < 100) canvas.drawFastVLine(left + target / 2, y, 2, yellow);
  }
  canvas.drawFastVLine(x, y, 2, white);
  uint16_t brown = rgb(255, 110, 0);
  canvas.drawFastHLine(x - 1, 27, 3, brown);
  canvas.drawFastHLine(x - 2, 28, 5, brown);
  canvas.drawFastHLine(x - 1, 29, 3, brown);
  canvas.drawPixel(x, 28, white);

  // Yard line, with an arrow the way the offense is going
  char yards[12];
  snprintf(yards, sizeof yards, "%d", std::min(g.ball, 100 - g.ball));
  int width = tinyWidth(yards);
  int from = constrain(x - width / 2, homeBall ? 12 : 8, (awayBall ? 52 : 56) - width);
  drawTiny(from, 22, yards, awayBall ? textColor(g.away) : homeBall ? textColor(g.home) : white);
  for (int i = 0; i < 3 && (awayBall || homeBall); i++) {
    canvas.drawFastVLine(awayBall ? from + width + 1 + i : from - 2 - i, 22 + i, 5 - 2 * i, white);
  }
}

// During a football game: score, possession, time left, down and field position
void drawFootball(const Game &g) {
  uint16_t white = rgb(255, 255, 255), yellow = rgb(255, 220, 0);
  bool half = strstr(g.status, "HALFTIME"), ended = strstr(g.status, "END_PERIOD"), delayed = strstr(g.status, "DELAY");
  bool playing = !half && !ended && !delayed;
  const Team *teams[] = {&g.away, &g.home};
  char buf[24];
  canvas.setTextSize(1);
  for (int i = 0; i < 2; i++) {
    const Team &team = *teams[i];
    const int y = i * 8;
    canvas.setTextColor(textColor(team));
    canvas.setCursor(0, y);
    canvas.print(team.abbr);
    int nameWidth = strlen(team.abbr) * 6;
    snprintf(buf, sizeof buf, "%d", team.rank);
    if (team.rank && nameWidth + tinyWidth(buf) < 28) drawTiny(nameWidth, y + 2, buf, rgb(170, 170, 180));
    if (playing && g.possession == team.id) {
      canvas.drawFastHLine(29, y + 2, 3, white);
      canvas.drawFastHLine(28, y + 3, 5, white);
      canvas.drawFastHLine(29, y + 4, 3, white);
      canvas.drawPixel(30, y + 3, 0);
    }
    snprintf(buf, sizeof buf, "%d", team.score);
    canvas.setTextColor(yellow);
    canvas.setCursor(46 - 6 * (int)strlen(buf), y);
    canvas.print(buf);
  }
  if (!half) {
    periodLabel(g, buf, sizeof buf);
    canvas.setTextColor(white);
    canvas.setCursor(55 - (6 * (int)strlen(buf) - 1) / 2, 0);
    canvas.print(buf);
    if (!ended && g.clock[0] && strcmp(g.clock, "0:00") != 0) drawLabel(55 - tinyWidth(g.clock) / 2, 9, g.clock, white);
  }

  if (!playing) {
    statusText(g, buf, sizeof buf);
    canvas.setTextColor(yellow);
    canvas.setCursor((65 - 6 * (int)strlen(buf)) / 2, 16);
    canvas.print(buf);
  } else if (g.down >= 1 && g.down <= 4) {
    static const char *const DOWNS[] = {"1ST", "2ND", "3RD", "4TH"};
    if (g.goalToGo) snprintf(buf, sizeof buf, "%s & GOAL", DOWNS[g.down - 1]);
    else snprintf(buf, sizeof buf, "%s & %d", DOWNS[g.down - 1], g.distance);
    drawLabel((64 - tinyWidth(buf)) / 2, 16, buf, white);
  }
  drawField(g, playing);
}

int clockWidth(const char *text) {
  int width = 0;
  for (; *text; text++) width += *text == ':' || *text == '.' ? 2 : 6;
  return width ? width - 1 : 0;
}

// Full-size text with a narrow colon and point
void drawGameClock(int x, int y, const char *text, uint16_t color) {
  canvas.setTextSize(1);
  canvas.setTextColor(color);
  for (; *text; text++) {
    if (*text == ':' || *text == '.') {
      if (*text == ':') canvas.drawPixel(x, y + 2, color);
      canvas.drawPixel(x, y + (*text == ':' ? 4 : 6), color);
      x += 2;
    } else {
      canvas.setCursor(x, y);
      canvas.print(String(*text));
      x += 6;
    }
  }
}

// During a basketball game: a team on each side with its score, name, bonus and
// fouls from top to bottom, and the clock, period and channel between them
void drawBasketball(const Game &g) {
  uint16_t white = rgb(255, 255, 255), yellow = rgb(255, 220, 0), grey = rgb(170, 170, 180);
  bool fouls = g.foulPeriod && g.foulPeriod == foulPeriod(g) && millis() - g.foulsAt < FOULS_STALE_AFTER;
  char buf[24];
  canvas.setTextSize(1);
  for (int i = 0; i < 2; i++) {
    const Team &team = i ? g.home : g.away;
    auto left = [&](int width) { return i ? std::min(52 - width / 2, 64 - width) : std::max(11 - width / 2, 0); };
    snprintf(buf, sizeof buf, "%d", team.score);
    int width = 6 * (int)strlen(buf) - 1;
    canvas.setTextColor(yellow);
    canvas.setCursor(width < 17 ? left(width) : i ? 47 : 0, 1);  // 3 digits need the edge, to clear the clock
    canvas.print(buf);

    snprintf(buf, sizeof buf, "%d", team.rank);
    int nameWidth = 6 * (int)strlen(team.abbr) - 1, rankWidth = team.rank ? tinyWidth(buf) + 1 : 0;
    if (nameWidth + rankWidth > 25) rankWidth = 0;  // no room
    int x = left(nameWidth + rankWidth);
    if (rankWidth) drawTiny(x, 12, buf, grey);
    canvas.setTextColor(textColor(team));
    canvas.setCursor(x + rankWidth, 10);
    canvas.print(team.abbr);

    if (!fouls) continue;
    auto outer = [&](int width) { return i ? std::min(left(width) + 1, 64 - width) : std::max(left(width) - 1, 0); };  // leaves room for the channel
    snprintf(buf, sizeof buf, "%d FLS", i ? g.homeFouls : g.awayFouls);
    drawLabel(outer(tinyWidth(buf)), 26, buf, white);
    const char *bonus = bonusText(g, i);
    drawLabel(outer(tinyWidth(bonus)), 19, bonus, rgb(255, 90, 0));
  }

  // The clock, or why it isn't running
  bool half = strstr(g.status, "HALFTIME");
  const char *stopped = half ? "HALF" : strstr(g.status, "DELAY") ? "DLAY" : strstr(g.status, "END_PERIOD") ? "END" : nullptr;
  const char *clock = stopped ? stopped : strcmp(g.clock, "0:00") == 0 ? "" : g.clock;
  drawGameClock(32 - clockWidth(clock) / 2, 1, clock, stopped ? yellow : white);
  if (!half) {
    periodLabel(g, buf, sizeof buf);
    drawLabel(32 - tinyWidth(buf) / 2, 11, buf, white);
  }
  // Five letters only just fit, and not beside BONUS+, so then they go a row lower
  int letters = strlen(g.network);
  bool wideBonus = fouls && (strlen(bonusText(g, false)) > 5 || strlen(bonusText(g, true)) > 5);
  if (letters <= 5) drawLabel(32 - tinyWidth(g.network) / 2, letters == 5 && wideBonus ? 26 : 19, g.network, rgb(0, 160, 255));
}

void drawBase(int x, int y, bool taken) {
  const int size = 4;
  for (int i = -size; i <= size; i++) {
    int wide = size - abs(i);
    if (taken) {
      canvas.drawFastHLine(x - wide, y + i, wide * 2 + 1, rgb(255, 220, 0));
    } else {
      canvas.drawPixel(x - wide, y + i, rgb(170, 170, 180));
      canvas.drawPixel(x + wide, y + i, rgb(170, 170, 180));
    }
  }
}

// During a baseball game: score, bases, inning, count, outs, batter and channel
void drawBaseball(const Game &g) {
  uint16_t white = rgb(255, 255, 255), yellow = rgb(255, 220, 0), grey = rgb(170, 170, 180);
  const Team *teams[] = {&g.away, &g.home};
  char buf[24];
  canvas.setTextSize(1);
  for (int i = 0; i < 2; i++) {
    const Team &team = *teams[i];
    const int y = i * 9;
    canvas.setTextColor(textColor(team));
    canvas.setCursor(0, y);
    canvas.print(team.abbr);
    snprintf(buf, sizeof buf, "%d", team.score);
    const int nameWidth = 6 * (int)strlen(team.abbr), scoreX = 40 - 6 * (int)strlen(buf);
    canvas.setTextColor(yellow);
    canvas.setCursor(scoreX, y);
    canvas.print(buf);
    snprintf(buf, sizeof buf, "%d", team.rank);
    if (team.rank && nameWidth + tinyWidth(buf) < scoreX) drawTiny(nameWidth, y + 2, buf, grey);
  }
  int networkX = 64 - tinyWidth(g.network);
  drawLabel(networkX, 27, g.network, rgb(0, 160, 255));

  // Between innings or stopped, there is no batter or count
  static const char *const HALVES[] = {"INN", "TOP", "MID", "BOT", "END"};
  bool delayed = strstr(g.status, "DELAY") || strstr(g.status, "SUSPEND");
  bool between = g.half == Game::MIDDLE || g.half == Game::END;
  if (delayed || between || g.outs < 0) {
    snprintf(buf, sizeof buf, "%s %d", HALVES[g.half], g.period);
    if (delayed) {
      drawLabel(53 - tinyWidth(buf) / 2, 5, buf, white);
      snprintf(buf, sizeof buf, strstr(g.status, "DELAY") ? "DELAY" : "SUSPENDED");
    }
    canvas.setTextColor(delayed || between ? yellow : white);
    canvas.setCursor((65 - 6 * (int)strlen(buf)) / 2, 19);
    canvas.print(buf);
    return;
  }

  drawBase(57, 10, g.onBase[0]);
  drawBase(51, 4, g.onBase[1]);
  drawBase(45, 10, g.onBase[2]);
  for (int i = 0; i < 3; i++) {  // the way the arrow points is the half
    int wide = g.half == Game::BOTTOM ? 2 - i : i;
    if (g.half != Game::NO_HALF) canvas.drawFastHLine(2 - wide, 20 + i, wide * 2 + 1, white);
  }
  canvas.setTextColor(white);
  canvas.setCursor(7, 18);
  canvas.print(g.period);
  snprintf(buf, sizeof buf, "%d-%d", g.balls, g.strikes);
  canvas.setCursor(g.period > 9 ? 24 : 18, 18);
  canvas.print(buf);
  for (int i = 0; i < 3; i++) {
    if (i < g.outs) canvas.fillRect(43 + i * 6, 19, 4, 4, rgb(255, 50, 30));
    else canvas.drawRect(43 + i * 6, 19, 4, 4, rgb(70, 70, 85));
  }
  copyText(buf, sizeof buf, g.batter);
  while (buf[0] && tinyWidth(buf) > networkX - 3) buf[strlen(buf) - 1] = 0;  // no room for all of it
  drawLabel(0, 27, buf, grey);
}

// After a baseball game: runs, hits and errors
void drawBaseballFinal(const Game &g) {
  uint16_t white = rgb(255, 255, 255), grey = rgb(170, 170, 180), dim = rgb(120, 120, 120);
  const int COLUMNS[] = {33, 47, 60};  // the middle of each
  char buf[12];
  if (g.period == LEAGUES[g.league].periods) copyText(buf, sizeof buf, "FINAL");
  else snprintf(buf, sizeof buf, g.period > 9 ? "F/%d" : "FINAL/%d", g.period);
  drawLabel(0, 0, buf, grey);
  drawLabel(COLUMNS[0] - 1, 0, "R", grey);
  drawLabel(COLUMNS[1] - 1, 0, "H", grey);
  drawLabel(COLUMNS[2] - 1, 0, "E", grey);
  const Team *teams[] = {&g.away, &g.home};
  canvas.setTextSize(1);
  for (int i = 0; i < 2; i++) {
    const Team &team = *teams[i];
    bool lost = team.score < teams[!i]->score;
    const int y = 7 + i * 13;
    uint8_t r = team.color >> 16, gr = team.color >> 8, b = team.color;
    bool light = !lost && r * 3 + gr * 6 + b > 1500;  // dark text on light colors
    if (lost) r /= 4, gr /= 4, b /= 4;
    canvas.fillRect(0, y, 64, 12, rgb(r, gr, b));
    uint16_t text = light ? 0 : lost ? dim : white;
    canvas.setTextColor(text);
    canvas.setCursor(2, y + 3);
    canvas.print(team.abbr);
    const int values[] = {team.score, team.hits, team.errors};
    for (int j = 0; j < 3; j++) {
      snprintf(buf, sizeof buf, "%d", values[j]);
      int x = COLUMNS[j] - (6 * (int)strlen(buf) - 1) / 2;
      if (j == 0 && !lost && !light) canvas.setTextColor(rgb(255, 220, 0));
      canvas.setCursor(x, y + 3);
      canvas.print(buf);
      canvas.setTextColor(text);
      if (j || !team.rank) continue;
      snprintf(buf, sizeof buf, "%d", team.rank);
      int rankX = 2 + 6 * (int)strlen(team.abbr);
      if (rankX + tinyWidth(buf) < x) drawTiny(rankX, y + 5, buf, text);
    }
  }
}

void drawGame(const Game &g, bool hour24) {
  canvas.fillScreen(0);
  if (isWaiting(g)) return drawUpcoming(g, hour24);
  if (g.phase == LIVE) return isBasketball(g) ? drawBasketball(g) : isBaseball(g) ? drawBaseball(g) : drawFootball(g);

  bool over = g.phase == FINISHED;
  if (isBaseball(g) && strstr(g.status, "FINAL") && g.away.hits >= 0 && g.home.hits >= 0) return drawBaseballFinal(g);
  drawTeam(0, g.away, g, over && g.away.score < g.home.score);
  drawTeam(11, g.home, g, over && g.home.score < g.away.score);
  char buf[24];
  statusText(g, buf, sizeof buf);
  canvas.setTextSize(1);
  canvas.setTextColor(rgb(170, 170, 180));
  canvas.setCursor((64 - 6 * (int)strlen(buf) + 1) / 2, 24);
  canvas.print(buf);
}

// A player running for the end zone. done goes from 0 to 1.
void drawRun(const Team &team, float done, uint32_t ms) {
  uint16_t color = textColor(team), white = rgb(255, 255, 255);
  const int ground = 22, goal = 100 - (int)(done * 78);  // the goal line comes in from the right
  canvas.fillRect(0, ground, 64, 10, rgb(0, 110, 35));
  for (int x = goal - 96; x < goal; x += 12) canvas.drawFastVLine(x, ground, 10, rgb(150, 190, 150));
  canvas.fillRect(goal, ground, 64, 10, color);
  canvas.fillRect(goal, ground, 2, 10, white);
  for (int i = 0; i < 4; i++) {  // speed lines
    int x = 64 - (int)(ms / 6 + i * 29) % 90;
    canvas.drawFastHLine(x, 4 + i * 5, 7, rgb(60, 60, 75));
  }
  // H jersey, S skin, W white, B ball
  static const char *const BODY[] = {"...WWW..", "...WWSW.", "...WWS..", "..HHHH..", ".SHHHHBB", "S.HHHSBB", "..HHHH.."};
  static const char *const LEGS[3][5] = {
    {"..WWWW..", ".WW..WW.", "WW....WW", "S......S", "........"},
    {"..WWW...", "..WWWW..", ".WW.WW..", "WS..WW..", "....SS.."},
    {"..WWW...", "...WW...", "..WWW...", "..SWW...", "...SS..."},
  };
  static const uint8_t STEPS[] = {0, 1, 2, 1};
  const int step = STEPS[ms / 80 % 4], x = 20 + (int)(done * 14), y = ground - 7 - (step == 0);
  for (int row = 0; row < 12; row++) {
    const char *line = row < 7 ? BODY[row] : LEGS[step][row - 7];
    for (int i = 0; i < 8; i++) {
      if (line[i] == '.') continue;
      canvas.drawPixel(x + i, y + row, line[i] == 'H' ? color : line[i] == 'S' ? rgb(200, 130, 80) : line[i] == 'B' ? rgb(255, 110, 0) : white);
    }
  }
}

// A kick through the goalposts, seen from behind the kicker
void drawKick(bool far, float done, uint32_t ms) {
  const int bar = far ? 15 : 19, half = far ? 7 : 11, height = far ? 11 : 16;
  const int ground = far ? 24 : 27;
  canvas.fillRect(0, ground, 64, 32 - ground, rgb(0, 110, 35));
  bool through = done > 0.85f;
  uint16_t post = through && ms / 70 % 2 ? rgb(255, 255, 255) : rgb(255, 200, 0);
  canvas.fillRect(31, bar, 2, ground - bar, post);
  canvas.drawFastHLine(32 - half, bar, half * 2, post);
  canvas.drawFastVLine(32 - half, bar - height, height, post);
  canvas.drawFastVLine(31 + half, bar - height, height, post);

  // The ball rises, shrinks and turns end over end, starting from one side
  float flight = std::min(1.0f, done / 0.95f);
  int x = lroundf((far ? 14 : 24) + flight * (far ? 18 : 8)), y = lroundf(29 + flight * (bar - height / 2 - 29) - 14 * flight * (1 - flight));
  int size = flight < 0.3f ? 4 : flight < 0.65f ? 3 : 2;
  bool upright = ms / 90 % 2;
  uint16_t brown = rgb(255, 110, 0);
  for (int i = -size; i <= size; i++) {
    int wide = (size - abs(i) + 1) / 2;
    if (upright) canvas.drawFastHLine(x - wide, y + i, wide * 2 + 1, brown);
    else canvas.drawFastVLine(x + i, y - wide, wide * 2 + 1, brown);
  }
  canvas.drawPixel(x, y, rgb(255, 255, 255));
}

// A shot at the basket, from further out for more points
void drawShot(const Team &team, Celebration::Kind kind, float done, uint32_t ms) {
  uint16_t color = textColor(team), white = rgb(255, 255, 255), skin = rgb(200, 130, 80), orange = rgb(255, 90, 0);
  const int floor = 28, rim = 13;
  bool three = kind == Celebration::THREE_POINTER, free = kind == Celebration::FREE_THROW;
  const int from = three ? 5 : free ? 23 : 32;  // the shooter
  canvas.fillRect(0, floor, 64, 4, rgb(120, 65, 20));
  canvas.fillRect(from + (three ? 6 : 5), floor, 2, 4, three || free ? white : rgb(120, 65, 20));  // three-point or free throw line

  // The ball goes up from the hands, over the rim and down through the net
  const float RELEASE = 0.2f, ARRIVE = SHOT_ARRIVES;
  const int handX = from + 4, handY = floor - 14, hoopX = 53;
  int jump = free ? 0 : lroundf(3 * std::max(0.0f, 1 - fabsf(done - RELEASE) / RELEASE));
  float x = handX, y = handY - jump;
  bool swish = done >= ARRIVE;
  if (swish) {
    x = hoopX;
    y = rim + (done - ARRIVE) / (1 - ARRIVE) * 12;
  } else if (done > RELEASE) {
    float flight = (done - RELEASE) / (ARRIVE - RELEASE);
    x = handX + flight * (hoopX - handX);
    y = handY - 3 * !free + flight * (rim - handY + 3 * !free) - (three ? 40 : free ? 32 : 28) * flight * (1 - flight);
  }

  canvas.fillRect(59, 3, 2, 11, white);  // backboard and post
  canvas.fillRect(62, 8, 2, floor - 8, rgb(100, 100, 115));
  canvas.drawFastHLine(61, 9, 1, rgb(100, 100, 115));
  int sway = swish && ms / 60 % 2;
  for (int i = 0; i < 5; i++) {  // net
    for (int j = i % 2; j < 7 - i / 2; j += 2) {
      if (j >= i / 2) canvas.drawPixel(50 + j + (i > 2 ? sway : 0), rim + 1 + i, rgb(150, 150, 165));
    }
  }
  if (done > RELEASE && !swish) {  // trail
    for (int i = 1; three && i <= 3; i++) {
      float before = std::max(0.0f, (done - i * 0.035f - RELEASE) / (ARRIVE - RELEASE));
      canvas.drawPixel(lroundf(handX + before * (hoopX - handX)), lroundf(handY - 3 + before * (rim - handY + 3) - 40 * before * (1 - before)), i == 1 ? rgb(255, 200, 0) : rgb(150, 50, 0));
    }
  }
  int bx = lroundf(x), by = lroundf(y);
  canvas.fillRect(bx - 1, by - 2, 3, 5, orange);
  canvas.fillRect(bx - 2, by - 1, 5, 3, orange);
  canvas.drawPixel(bx, by, rgb(120, 40, 0));
  canvas.drawFastHLine(50, rim, 8, rgb(255, 40, 0));  // the front of the rim

  const int top = floor - 12 - jump;  // the shooter, arms up
  canvas.fillRect(from, top, 3, 3, skin);
  canvas.fillRect(from - 1, top + 3, 4, 4, color);
  canvas.drawLine(from + 3, top + 3, from + 4, top + 1, skin);
  canvas.fillRect(from - 1, top + 7, 4, 2, color);
  canvas.drawFastVLine(from - 1, top + 9, 3, skin);
  canvas.drawFastVLine(from + 2, top + 9, 3, skin);
}

// A home run over the wall
void drawHomeRun(const Team &team, float done, uint32_t ms) {
  uint16_t color = textColor(team), white = rgb(255, 255, 255), skin = rgb(200, 130, 80), yellow = rgb(255, 220, 0), wood = rgb(220, 150, 60);
  for (int i = 0; i < 40; i++) {  // the crowd
    uint16_t shirt = i % 3 == 0 ? color : i % 3 == 1 ? rgb(90, 90, 110) : rgb(150, 110, 80);
    if ((i + ms / 120) % 3) canvas.drawPixel(40 + i * 17 % 24, 12 + (i * 5 + i / 8) % 7, shirt);
  }
  canvas.fillRect(0, 27, 64, 5, rgb(0, 110, 35));
  canvas.fillRect(0, 28, 18, 4, rgb(120, 65, 20));
  canvas.fillRect(40, 20, 24, 7, rgb(0, 70, 40));  // the wall
  canvas.drawFastHLine(40, 19, 24, yellow);

  const int x = 8, top = 15;  // the batter
  canvas.drawFastHLine(x, top - 1, 4, color);
  canvas.fillRect(x, top, 3, 2, skin);
  canvas.fillRect(x - 1, top + 2, 4, 5, color);
  for (int i : {-1, 0}) canvas.drawLine(x + i, top + 7, x + i - 2, top + 12, white);
  for (int i : {1, 2}) canvas.drawLine(x + i, top + 7, x + i + 2, top + 12, white);
  if (done < BAT_HITS * 0.75f) canvas.drawLine(x - 1, top + 2, x - 5, top - 5, wood);
  else if (done < BAT_HITS * 1.15f) canvas.drawLine(x + 3, top + 4, x + 10, top + 4, wood);
  else canvas.drawLine(x, top + 1, x - 6, top + 1, wood);

  const int hitX = 17, hitY = 19;
  auto flightX = [&](float part) { return (int)lroundf(hitX + part * 40); };
  auto flightY = [&](float part) { return (int)lroundf(hitY - part * 5 - 33 * part * (1 - part)); };
  float flight = (done - BAT_HITS) / (1 - BAT_HITS);
  for (int i = 1; i < 5; i++) {  // trail
    float before = flight - i * 0.045f;
    if (before > 0) canvas.drawPixel(flightX(before), flightY(before), i < 3 ? yellow : rgb(140, 80, 0));
  }
  if (flight < 0) canvas.fillRect(hitX + (int)((1 - done / BAT_HITS) * 47), 18, 2, 2, white);  // the pitch
  else canvas.fillRect(flightX(flight) - 1, flightY(flight) - 1, 2, 2, white);
  for (int i = 0; flight >= 0 && flight < 0.1f && i < 9; i++) {
    if (i != 4) canvas.drawPixel(hitX + (i % 3 - 1) * 3, hitY + (i / 3 - 1) * 3, yellow);
  }
}

// What was scored, over the team's logo and new score
void drawScored(int league, const Team &team, const char *text, bool confetti, uint32_t ms) {
  uint16_t color = textColor(team), white = rgb(255, 255, 255), yellow = rgb(255, 220, 0);
  for (int i = 0; confetti && i < 26; i++) {
    int y = (int)(i * 23 + ms / (28 + i % 4 * 9)) % 38 - 3;
    canvas.drawPixel((i * 37 + i / 9) % 64, y, i % 3 == 0 ? white : i % 3 == 1 ? color : yellow);
  }
  char typed[16];  // the words appear a letter at a time
  copyText(typed, std::min((size_t)(ms / 45) + 2, sizeof typed), text);
  int x = (65 - 6 * (int)strlen(text)) / 2;
  canvas.fillRect(0, 1, 64, 9, 0);  // keeps the words readable
  canvas.setTextSize(1);
  canvas.setTextColor(ms / 220 % 2 ? white : color);
  canvas.setCursor(x, 2);
  canvas.print(typed);
  char score[8];
  snprintf(score, sizeof score, "%d", team.score);
  drawLogo(strlen(score) > 2 ? 1 : 4, 12, league, team);
  int width = 12 * (int)strlen(score) - 2;
  canvas.fillRect(46 - width / 2 - 1, 13, width + 2, 16, 0);
  canvas.setTextSize(2);
  canvas.setTextColor(yellow);
  canvas.setCursor(46 - width / 2, 14);
  canvas.print(score);
}

// Draws the moment ms after the start. Returns false once it is over.
bool drawCelebration(const Celebration &c, uint32_t ms) {
  const CelebrationStyle &style = CELEBRATION_STYLES[c.kind];
  if (ms >= style.total) return false;
  canvas.fillScreen(0);
  float done = (float)ms / style.action;
  char text[24];
  if (c.count > 1) snprintf(text, sizeof text, "%d FT GOOD", c.count);
  else copyText(text, sizeof text, style.text);
  if (ms >= style.action) drawScored(c.league, c.team, text, c.kind == Celebration::TOUCHDOWN || c.kind == Celebration::THREE_POINTER || c.isHomeRun(), ms - style.action);
  else if (c.isHomeRun()) drawHomeRun(c.team, done, ms);
  else if (c.isBasket()) drawShot(c.team, c.kind, done, ms);
  else if (c.kind == Celebration::TOUCHDOWN || c.kind == Celebration::TWO_POINTS) drawRun(c.team, done, ms);
  else drawKick(c.kind == Celebration::FIELD_GOAL, done, ms);
  return true;
}

// Whether a score gets a sound as well. Call with stateLock held.
bool wantsSound(const Celebration &c, const tm &t) {
  if (!settings.sounds) return false;
  if (settings.quietAtNight && (t.tm_hour >= 22 || t.tm_hour < 7)) return false;
  if (settings.soundsForAll) return true;
  return std::any_of(settings.follows, settings.follows + settings.followCount, [&](const Follow &f) {
    return f.kind == Follow::TEAM && f.league == c.league && f.id == c.team.id;
  });
}

bool isCurrent(const Game &g, time_t now) { return g.day == sportsDay(now) && millis() - g.fetchedAt < SCORES_STALE_AFTER; }

// Keeps the clock up instead of today's games, until this is called again or
// the next day's games start. Returns false if there are no games to show.
int32_t clockOnlyDay = 0;
bool toggleClockOnly(time_t now) {
  if (clockOnlyDay == sportsDay(now)) {
    clockOnlyDay = 0;
    return true;
  }
  xSemaphoreTake(stateLock, portMAX_DELAY);
  bool any = settings.sports && std::any_of(games.begin(), games.end(), [&](const Game &g) { return isCurrent(g, now); });
  xSemaphoreGive(stateLock);
  if (any) clockOnlyDay = sportsDay(now);
  return any;
}

// Draws the clock, or in sports mode takes turns between today's games.
// Returns true during an animation, which needs drawing again right away.
bool drawScreen(const tm &t, time_t now) {
  static uint32_t switchedAt = 0;
  static size_t slot = 0;
  static uint32_t onPanel = 0;  // id of the game being shown, 0 for the clock
  static Celebration current;
  static uint32_t startedAt = 0;
  static bool celebrating = false;
  uint32_t scoredGame = 0;  // the game to show after its animation
  while (true) {
    int soundVolume = 0;  // 0 for no sound
    xSemaphoreTake(stateLock, portMAX_DELAY);
    if (!settings.sports) clockOnlyDay = 0;
    if (!settings.sports || clockOnlyDay == sportsDay(now)) {
      celebrations.clear();
      celebrating = false;
    }
    if (!celebrating) {
      uint32_t ms = millis();
      auto old = [&](const Celebration &c) { return c.isBasket() && ms - c.at > BASKET_AGE; };
      celebrations.erase(std::remove_if(celebrations.begin(), celebrations.end(), old), celebrations.end());
      auto next = std::find_if(celebrations.begin(), celebrations.end(), [&](const Celebration &c) { return !c.isBasket() || c.game == onPanel; });
      if (next != celebrations.end()) {
        current = *next;
        celebrations.erase(next);
        startedAt = ms;
        celebrating = true;
        if (wantsSound(current, t)) soundVolume = settings.volume;
      }
    }
    xSemaphoreGive(stateLock);
    if (!celebrating) break;
    if (soundVolume) startScoreSound(current.kind, soundVolume);
    if (drawCelebration(current, millis() - startedAt)) {
      return true;
    }
    celebrating = false;
    scoredGame = current.game;
  }

  Game game;
  bool showGame = false, hour24;
  xSemaphoreTake(stateLock, portMAX_DELAY);
  hour24 = settings.hour24;
  if (clockOnlyDay == sportsDay(now)) {  // then start again with the first game
    slot = 0;
    switchedAt = millis();
  } else if (settings.sports) {
    std::vector<const Game *> shown;
    for (const Game &g : games) {
      if (isCurrent(g, now)) shown.push_back(&g);
    }
    bool stay = settings.stayLive && std::any_of(shown.begin(), shown.end(), [](const Game *g) { return isPlaying(*g); });
    if (stay) shown.erase(std::remove_if(shown.begin(), shown.end(), [](const Game *g) { return !isPlaying(*g); }), shown.end());
    size_t slots = shown.size() + (settings.sportsClock && !stay ? 1 : 0);
    if (millis() - switchedAt >= settings.gameSeconds * 1000 - 100) {
      switchedAt = millis();
      slot++;
    }
    for (size_t i = 0; scoredGame && i < shown.size(); i++) {
      if (shown[i]->id != scoredGame) continue;
      slot = i;
      switchedAt = millis();
    }
    if (slot >= slots) slot = 0;
    if (slot < shown.size()) {
      game = *shown[slot];
      showGame = true;
    }
  }
  xSemaphoreGive(stateLock);
  onPanel = showGame ? game.id : 0;
  if (!showGame) {
    drawClock(t, now);
    return false;
  }
  drawGame(game, hour24);
  return false;
}
