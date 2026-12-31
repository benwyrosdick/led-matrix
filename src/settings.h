#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include "sports.h"

// A team, a conference, a top 25 or a playoff whose games to show
struct Follow {
  enum Kind { TEAM, CONFERENCE, TOP25, PLAYOFF };
  int league = 0;
  Kind kind = TEAM;
  int id = 0;     // team id, for teams
  int group = 0;  // ESPN's id for the set of games to download, 0 for its default
  char name[48] = "";
};
const char *const FOLLOW_KINDS[] = {"team", "conf", "top25", "playoff"};
const int FOLLOW_KIND_COUNT = sizeof FOLLOW_KINDS / sizeof FOLLOW_KINDS[0];
const int MAX_FOLLOWS = 20;

// Everything the settings page can change. To add a setting: add a field here,
// a line in toJson and fromJson, and a control in web/index.html.
struct Settings {
  String place = "Hoover, Alabama, United States";
  float lat = 33.4054, lon = -86.8114;
  String tz = "CST6CDT,M3.2.0,M11.1.0";  // POSIX rule, handles daylight saving
  bool hour24 = false;
  bool ampm = true;
  bool celsius = false;
  // What the weather area shows; the text ones take turns
  bool showIcon = true;
  bool showTemp = true;
  bool showHigh = true;
  bool showLow = true;
  bool showSunrise = true;
  bool showSunset = true;
  bool sports = false;      // show games when there are any, else always the clock
  bool sportsClock = true;  // include the clock when showing games
  bool stayLive = false;    // while games are being played, show only those
  int gameSeconds = 8;      // how long each game stays up
  Follow follows[MAX_FOLLOWS];
  int followCount = 0;
  int brightness = 40;  // 0-255
  bool dimAtNight = false;   // from sunset to sunrise
  int nightBrightness = 30;  // percent of brightness
  // On boards with a speaker
  bool sounds = false;        // with the scoring animations
  bool soundsForAll = false;  // else only when a team in follows scores
  bool quietAtNight = true;   // 10 PM to 7 AM
  int volume = 60;            // percent

  void toJson(JsonObject o) const {
    o["place"] = place.c_str();
    o["lat"] = lat;
    o["lon"] = lon;
    o["tz"] = tz.c_str();
    o["hour24"] = hour24;
    o["ampm"] = ampm;
    o["celsius"] = celsius;
    o["showIcon"] = showIcon;
    o["showTemp"] = showTemp;
    o["showHigh"] = showHigh;
    o["showLow"] = showLow;
    o["showSunrise"] = showSunrise;
    o["showSunset"] = showSunset;
    o["sports"] = sports;
    o["sportsClock"] = sportsClock;
    o["stayLive"] = stayLive;
    o["gameSeconds"] = gameSeconds;
    JsonArray list = o["follows"].to<JsonArray>();
    for (int i = 0; i < followCount; i++) {
      JsonObject f = list.add<JsonObject>();
      f["league"] = LEAGUES[follows[i].league].key;
      f["kind"] = FOLLOW_KINDS[follows[i].kind];
      f["id"] = follows[i].id;
      f["group"] = follows[i].group;
      f["name"] = follows[i].name;
    }
    o["brightness"] = brightness;
    o["dimAtNight"] = dimAtNight;
    o["nightBrightness"] = nightBrightness;
    o["sounds"] = sounds;
    o["soundsForAll"] = soundsForAll;
    o["quietAtNight"] = quietAtNight;
    o["volume"] = volume;
  }

  // Applies the keys that are present. Returns an error message, or nullptr if
  // all were valid; after an error, discard this copy.
  const char *fromJson(JsonObjectConst o) {
    if (o["place"].is<const char *>()) place = o["place"].as<const char *>();
    if (o["tz"].is<const char *>()) tz = o["tz"].as<const char *>();
    if (o["lat"].is<float>()) lat = o["lat"];
    if (o["lon"].is<float>()) lon = o["lon"];
    if (o["hour24"].is<bool>()) hour24 = o["hour24"];
    if (o["ampm"].is<bool>()) ampm = o["ampm"];
    if (o["celsius"].is<bool>()) celsius = o["celsius"];
    if (o["showIcon"].is<bool>()) showIcon = o["showIcon"];
    if (o["showTemp"].is<bool>()) showTemp = o["showTemp"];
    if (o["showHigh"].is<bool>()) showHigh = o["showHigh"];
    if (o["showLow"].is<bool>()) showLow = o["showLow"];
    if (o["showSunrise"].is<bool>()) showSunrise = o["showSunrise"];
    if (o["showSunset"].is<bool>()) showSunset = o["showSunset"];
    if (o["sports"].is<bool>()) sports = o["sports"];
    if (o["sportsClock"].is<bool>()) sportsClock = o["sportsClock"];
    if (o["stayLive"].is<bool>()) stayLive = o["stayLive"];
    if (o["gameSeconds"].is<int>()) gameSeconds = o["gameSeconds"];
    if (gameSeconds < 3 || gameSeconds > 60) return "seconds per game must be 3 to 60";
    if (o["follows"].is<JsonArrayConst>()) {
      JsonArrayConst list = o["follows"];
      if (list.size() > MAX_FOLLOWS) return "you can follow up to 20";
      followCount = 0;
      for (JsonObjectConst f : list) {
        Follow &to = follows[followCount];
        to = Follow();
        to.league = findLeague(f["league"]);
        const char *kind = f["kind"] | "", *name = f["name"] | "";
        int k = 0;
        while (k < FOLLOW_KIND_COUNT && strcmp(kind, FOLLOW_KINDS[k]) != 0) k++;
        if (to.league < 0 || k == FOLLOW_KIND_COUNT || !name[0] || strlen(name) >= sizeof to.name) return "invalid team";
        to.kind = (Follow::Kind)k;
        to.id = f["id"] | 0;
        to.group = f["group"] | 0;
        copyText(to.name, sizeof to.name, name);
        followCount++;
      }
    }
    if (o["brightness"].is<int>()) brightness = o["brightness"];
    if (o["dimAtNight"].is<bool>()) dimAtNight = o["dimAtNight"];
    if (o["nightBrightness"].is<int>()) nightBrightness = o["nightBrightness"];
    if (o["sounds"].is<bool>()) sounds = o["sounds"];
    if (o["soundsForAll"].is<bool>()) soundsForAll = o["soundsForAll"];
    if (o["quietAtNight"].is<bool>()) quietAtNight = o["quietAtNight"];
    if (o["volume"].is<int>()) volume = o["volume"];
    if (place.isEmpty() || place.length() > 120) return "invalid place";
    if (tz.length() < 4 || tz.length() > 60) return "invalid time zone";
    if (!(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180)) return "invalid coordinates";
    if (brightness < 5 || brightness > 255) return "brightness must be 5 to 255";
    if (nightBrightness < 10 || nightBrightness > 90) return "night brightness must be 10 to 90";
    if (volume < 5 || volume > 100) return "volume must be 5 to 100";
    return nullptr;
  }
};
