#pragma once
// The wheel on the S3 board: what rolling and pressing it does, and the menu it
// opens. Reading the wheel itself is in wheel.h, so the simulator can use this too.
#include "face.h"

enum WheelKeys { ROLL_UP = 1, PRESS = 2, ROLL_DOWN = 4 };
enum WheelEvent { WHEEL_UP, WHEEL_DOWN, WHEEL_CLICK, WHEEL_DOUBLE, WHEEL_HOLD };
const char *const WHEEL_EVENTS[] = {"up", "down", "click", "double click", "hold"};

// Turns which keys are down into events. Call update often.
class WheelReader {
 public:
  // Without doubles, every press counts as a click right away
  template <typename Emit>
  void update(uint8_t keys, uint32_t now, bool doubles, Emit emit) {
    if (raw != down && now - rawAt >= 15) {  // steady, not bouncing
      uint8_t before = down;
      down = raw;
      if (down & ~before & PRESS) {
        pressedAt = now;
        held = false;
      }
      if (before & ~down & PRESS && !held) {
        if (!doubles || clicked) {
          emit(doubles ? WHEEL_DOUBLE : WHEEL_CLICK);
          clicked = false;
        } else {
          clicked = true;
          clickedAt = now;
        }
      }
      rolling = down == ROLL_UP || down == ROLL_DOWN;  // not while it's pressed
      if (rolling) {
        emit(down == ROLL_UP ? WHEEL_UP : WHEEL_DOWN);
        repeatAt = now + 450;
      }
    }
    if (keys != raw) {
      raw = keys;
      rawAt = now;
    }
    if (down & PRESS && !held && now - pressedAt >= 700) {
      held = true;
      clicked = false;
      emit(WHEEL_HOLD);
    }
    if (clicked && !((down | raw) & PRESS) && now - clickedAt >= 350) {  // no second press came
      clicked = false;
      emit(WHEEL_CLICK);
    }
    if (rolling && (int32_t)(now - repeatAt) >= 0) {
      emit(down == ROLL_UP ? WHEEL_UP : WHEEL_DOWN);
      repeatAt = now + 180;
    }
  }

 private:
  uint8_t raw = 0, down = 0;
  bool held = false, clicked = false, rolling = false;
  uint32_t rawAt = 0, pressedAt = 0, clickedAt = 0, repeatAt = 0;
};

// Provided by main.cpp and the simulator
void startUpdateCheck();
void updateSummary(char *buf, size_t size);  // the version, or what the update check is doing
void clockAddress(char *buf, size_t size);

enum MenuItem { MENU_MODE, MENU_LIVE, MENU_SOUND, MENU_VOLUME, MENU_DIM, MENU_NIGHT, MENU_HOURS, MENU_UNITS, MENU_UPDATE, MENU_ADDRESS, MENU_ITEMS };
const char *const MENU_LABELS[] = {"MODE", "STAY ON LIVE", "SOUND", "VOLUME", "DIM AT NIGHT", "NIGHT LEVEL", "TIME", "TEMP", "UPDATE", ""};
const uint32_t MENU_TIMEOUT = 20 * 1000;
const uint32_t BANNER_TIME = 1500;  // how long the brightness or mode stays up
const int BRIGHTNESS_STEPS[] = {5, 8, 12, 18, 27, 40, 60, 90, 130, 185, 255};  // even steps to the eye
const int BRIGHTNESS_STEP_COUNT = sizeof BRIGHTNESS_STEPS / sizeof BRIGHTNESS_STEPS[0];

volatile bool menuOpen = false;
bool screenOff = false;
uint32_t unsavedSince = 0;  // millis() of the last settings change made with the wheel, 0 once stored
int menuItem = 0;
bool menuEditing = false;  // rolling changes the value instead of the item
uint32_t menuUsedAt = 0;
uint32_t bannerAt = 0;     // millis(), 0 for never
const char *bannerText = nullptr;  // nullptr for the brightness
bool barForNight = false;

void showBanner(const char *text) {
  bannerText = text;
  bannerAt = std::max<uint32_t>(1, millis());
}

void changeSettings(const Settings &changed) {
  applySettings(changed);
  unsavedSince = std::max<uint32_t>(1, millis());
}

void closeMenu() { menuOpen = menuEditing = false; }

// After dark with dimming on, this changes the night level, so the day's stays as it was
void stepBrightness(int direction, const tm &t) {
  Settings s = settings;
  barForNight = dimmedNow(t);
  if (barForNight) {
    s.nightBrightness = constrain((s.nightBrightness + 5) / 10 * 10 + direction * 10, 10, 90);
  } else if (direction > 0) {
    for (int step : BRIGHTNESS_STEPS) {
      if (step <= settings.brightness) continue;
      s.brightness = step;
      break;
    }
  } else {
    for (int step : BRIGHTNESS_STEPS) {
      if (step < settings.brightness) s.brightness = step;
    }
  }
  showBanner(nullptr);
  if (s.brightness != settings.brightness || s.nightBrightness != settings.nightBrightness) changeSettings(s);
}

void menuClick() {
  Settings s = settings;
  switch (menuItem) {
    case MENU_MODE: s.sports = !s.sports; break;
    case MENU_LIVE: s.stayLive = !s.stayLive; break;
    case MENU_SOUND: s.sounds = !s.sounds; break;
    case MENU_DIM: s.dimAtNight = !s.dimAtNight; break;
    case MENU_HOURS: s.hour24 = !s.hour24; break;
    case MENU_UNITS: s.celsius = !s.celsius; break;
    case MENU_VOLUME:
    case MENU_NIGHT:
      menuEditing = !menuEditing;
      if (!menuEditing && menuItem == MENU_VOLUME) startScoreSound(Celebration::FREE_THROW, s.volume);  // to judge it
      return;
    case MENU_UPDATE: startUpdateCheck(); return;
    default: return;
  }
  changeSettings(s);
}

void menuRoll(int direction) {  // 1 for up
  if (!menuEditing) {
    menuItem = (menuItem - direction + MENU_ITEMS) % MENU_ITEMS;
    return;
  }
  Settings s = settings;
  if (menuItem == MENU_VOLUME) s.volume = constrain(s.volume + direction * 5, 5, 100);
  else s.nightBrightness = constrain(s.nightBrightness + direction * 10, 10, 90);
  changeSettings(s);
}

void handleWheel(WheelEvent event, const tm &t, time_t now) {
  static uint32_t wokeAt = 0;
  if (screenOff) {  // anything wakes it, and does nothing else
    screenOff = false;
    wokeAt = millis();
    return;
  }
  if (event == WHEEL_CLICK && wokeAt && millis() - wokeAt < 1000) return;  // the second press of two to wake it
  if (menuOpen) {
    menuUsedAt = millis();
    if (event == WHEEL_HOLD) closeMenu();
    else if (event == WHEEL_UP || event == WHEEL_DOWN) menuRoll(event == WHEEL_UP ? 1 : -1);
    else menuClick();
    return;
  }
  switch (event) {
    case WHEEL_UP: stepBrightness(1, t); break;
    case WHEEL_DOWN: stepBrightness(-1, t); break;
    case WHEEL_CLICK: {
      bool switched = toggleClockOnly(now);
      if (!settings.sports || (switched && clockOnlyDay)) showBanner("CLOCK");
      else showBanner(switched ? "SPORTS" : "NO GAMES");
      break;
    }
    case WHEEL_DOUBLE: screenOff = true; break;
    case WHEEL_HOLD:
      menuOpen = true;
      menuEditing = false;
      menuItem = 0;
      menuUsedAt = millis();
      bannerAt = 0;
      break;
  }
}

void menuValue(int item, char *buf, size_t size) {
  const Settings &s = settings;
  auto onOff = [&](bool on) { copyText(buf, size, on ? "ON" : "OFF"); };
  switch (item) {
    case MENU_MODE: copyText(buf, size, s.sports ? "SPORTS" : "CLOCK"); break;
    case MENU_LIVE: onOff(s.stayLive); break;
    case MENU_SOUND: onOff(s.sounds); break;
    case MENU_VOLUME: snprintf(buf, size, "%d%%", s.volume); break;
    case MENU_DIM: onOff(s.dimAtNight); break;
    case MENU_NIGHT: snprintf(buf, size, "%d%%", s.nightBrightness); break;
    case MENU_HOURS: copyText(buf, size, s.hour24 ? "24 H" : "12 H"); break;
    case MENU_UNITS: copyText(buf, size, s.celsius ? "C" : "F"); break;
    case MENU_UPDATE: updateSummary(buf, size); break;
    default: clockAddress(buf, size);
  }
}

void drawMenu() {
  const int ROWS = 4;
  const uint16_t white = rgb(255, 255, 255), yellow = rgb(255, 220, 0), blue = rgb(0, 160, 255);
  canvas.fillScreen(0);
  int first = constrain(menuItem - 1, 0, MENU_ITEMS - ROWS);
  for (int row = 0; row < ROWS; row++) {
    int item = first + row, y = row * 8;
    bool chosen = item == menuItem;
    char value[24];
    menuValue(item, value, sizeof value);
    int x = 62 - tinyWidth(value);
    if (chosen && !menuEditing) canvas.fillRect(0, y, 64, 7, rgb(0, 50, 110));
    if (chosen && menuEditing) canvas.fillRect(x - 2, y, 64 - x + 2, 7, yellow);
    drawLabel(2, y + 1, MENU_LABELS[item], chosen ? white : rgb(140, 140, 155));
    drawLabel(x, y + 1, value, !chosen ? blue : menuEditing ? 0 : yellow);
  }
}

// Over the bottom of whatever is on the panel
void drawBanner() {
  canvas.fillRect(0, 16, 64, 16, 0);
  if (bannerText) {
    canvas.setTextSize(1);
    canvas.setTextColor(rgb(255, 180, 0));
    canvas.setCursor((65 - 6 * (int)strlen(bannerText)) / 2, 20);
    canvas.print(bannerText);
    return;
  }
  int filled = 60;
  if (barForNight) {
    filled = 60 * settings.nightBrightness / 90;
  } else {
    int step = 1;
    while (step < BRIGHTNESS_STEP_COUNT && BRIGHTNESS_STEPS[step] <= settings.brightness) step++;
    filled = 60 * step / BRIGHTNESS_STEP_COUNT;
  }
  const char *label = barForNight ? "NIGHT LEVEL" : "BRIGHTNESS";
  drawLabel((65 - tinyWidth(label)) / 2, 19, label, rgb(255, 255, 255));
  canvas.fillRect(2, 26, 60, 3, rgb(50, 50, 60));
  canvas.fillRect(2, 26, filled, 3, rgb(255, 180, 0));
}

// Draws what belongs on the panel now. Returns true if it needs drawing again right away.
bool showScreen(const tm &t, time_t now) {
  if (menuOpen && millis() - menuUsedAt >= MENU_TIMEOUT) closeMenu();
  bool again = false;
  if (screenOff) {
    canvas.fillScreen(0);
    xSemaphoreTake(stateLock, portMAX_DELAY);
    celebrations.clear();
    xSemaphoreGive(stateLock);
  } else if (menuOpen) {
    drawMenu();
  } else {
    again = drawScreen(t, now);
    if (bannerAt && millis() - bannerAt < BANNER_TIME) {
      drawBanner();
      again = true;
    } else {
      bannerAt = 0;
    }
  }
  present();
  return again;
}
