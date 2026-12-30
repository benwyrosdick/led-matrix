#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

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
  int brightness = 40;  // 0-255

  void toJson(JsonObject o) const {
    o["place"] = place;
    o["lat"] = lat;
    o["lon"] = lon;
    o["tz"] = tz;
    o["hour24"] = hour24;
    o["ampm"] = ampm;
    o["celsius"] = celsius;
    o["showIcon"] = showIcon;
    o["showTemp"] = showTemp;
    o["showHigh"] = showHigh;
    o["showLow"] = showLow;
    o["showSunrise"] = showSunrise;
    o["showSunset"] = showSunset;
    o["brightness"] = brightness;
  }

  // Applies the keys that are present. Returns an error message, or nullptr if
  // all were valid; after an error, discard this copy.
  const char *fromJson(JsonObjectConst o) {
    if (o["place"].is<const char *>()) place = o["place"].as<String>();
    if (o["tz"].is<const char *>()) tz = o["tz"].as<String>();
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
    if (o["brightness"].is<int>()) brightness = o["brightness"];
    if (place.isEmpty() || place.length() > 120) return "invalid place";
    if (tz.length() < 4 || tz.length() > 60) return "invalid time zone";
    if (!(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180)) return "invalid coordinates";
    if (brightness < 5 || brightness > 255) return "brightness must be 5 to 255";
    return nullptr;
  }
};
