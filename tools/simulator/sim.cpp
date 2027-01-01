// Runs the clock's own code for serve.py. Reads one command per line, and
// answers each with "<ok 1|0> <length>\n" followed by that many bytes.
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <utility>
#include "controls.h"
#include "effects.h"

// The team logos, which PlatformIO embeds in the firmware
asm(R"(
.section .rodata
.global _binary_src_logos_bin_start
.global _binary_src_logos_bin_end
_binary_src_logos_bin_start: .incbin "logos.bin"
_binary_src_logos_bin_end:
.previous
)");

void present() {}

std::string soundsStarted;  // for the browser to play
void startScoreSound(Celebration::Kind kind, int volume) {
  soundsStarted += std::to_string(kind) + " " + std::to_string(volume) + "\n";
}

WheelReader wheel;
uint8_t wheelKeys = 0;
void updateWheel(time_t now) {
  tm t;
  localtime_r(&now, &t);
  wheel.update(wheelKeys, millis(), !menuOpen && !screenOff, [&](WheelEvent event) { handleWheel(event, t, now); });
}
void startUpdateCheck() {}
void updateSummary(char *buf, size_t size) { copyText(buf, size, "DEV"); }
void clockAddress(char *buf, size_t size) { copyText(buf, size, "192.168.1.50"); }

struct FileReader {
  std::string data;
  size_t pos = 0;
  int pushed = -1;
  explicit FileReader(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    data.assign(std::istreambuf_iterator<char>(in), {});
  }
  int read() {
    if (pushed >= 0) return std::exchange(pushed, -1);
    return pos < data.size() ? (uint8_t)data[pos++] : -1;
  }
  size_t readBytes(char *to, size_t length) {
    size_t n = 0;
    for (int c; n < length && (c = read()) >= 0;) to[n++] = c;
    return n;
  }
  void unread(int c) { pushed = c; }
};

void reply(bool ok, const std::string &text) {
  std::cout << (ok ? 1 : 0) << ' ' << text.size() << '\n' << text << std::flush;
}

void applyTimezone() {
  setenv("TZ", settings.tz.c_str(), 1);
  tzset();
}

int main() {
  canvas.setTextWrap(false);
  applyTimezone();
  for (std::string line; std::getline(std::cin, line);) {
    std::istringstream in(line);
    std::string command;
    in >> command;
    if (command == "settings") {  // settings <json>: change them, answer with all of them
      JsonDocument doc;
      Settings changed = settings;
      if (deserializeJson(doc, line.substr(9)) || !doc.is<JsonObject>()) {
        reply(false, "invalid JSON");
        continue;
      }
      if (const char *error = changed.fromJson(doc.as<JsonObjectConst>())) {
        reply(false, error);
        continue;
      }
      applySettings(changed);
      JsonDocument all;
      settings.toJson(all.to<JsonObject>());
      std::string out;
      serializeJson(all, out);
      reply(true, out);
    } else if (command == "epoch") {  // epoch 2026-12-30T11:00, in the clock's time zone
      std::string text;
      in >> text;
      tm t{};
      bool ok = strptime(text.c_str(), "%Y-%m-%dT%H:%M", &t);
      t.tm_isdst = -1;
      reply(ok, std::to_string((long long)mktime(&t)));
    } else if (command == "local") {  // local <now>: the reverse of epoch
      long long seconds;
      in >> seconds;
      time_t now = seconds;
      tm t;
      char text[20];
      strftime(text, sizeof text, "%Y-%m-%dT%H:%M", localtime_r(&now, &t));
      reply(true, text);
    } else if (command == "brightness") {  // brightness <now>: the panel's, 0-255
      long long seconds;
      in >> seconds;
      time_t now = seconds;
      tm t;
      reply(true, std::to_string(panelBrightness(*localtime_r(&now, &t))));
    } else if (command == "sounds") {  // a "kind volume" line for each sound started since last asked
      reply(true, std::exchange(soundsStarted, ""));
    } else if (command == "sound") {  // sound <kind>: its 16-bit samples
      int kind = -1;
      in >> kind;
      std::string out;
      bool ok = kind >= 0 && kind < CELEBRATION_KINDS;
      if (ok) {
        ScoreSound sound((Celebration::Kind)kind);
        while (!sound.done()) {
          int16_t sample = sound.next() * 20000;  // as in sound.h
          out.append((const char *)&sample, 2);
        }
      }
      reply(ok, ok ? out : "unknown sound");
    } else if (command == "weatherurl") {
      reply(true, weatherUrl(settings));
    } else if (command == "weatherrequest") {  // goes up when the weather is outdated
      reply(true, std::to_string(weatherRequest));
    } else if (command == "weather") {  // weather <file>, or nothing for none
      std::string path;
      in >> path;
      Weather w;
      bool ok = path.empty();
      if (!ok) {
        JsonDocument doc;
        std::ifstream file(path);
        ok = !deserializeJson(doc, file) && readWeather(doc, w);
      }
      if (ok) weather = w;
      reply(ok, "");
    } else if (command == "scoreurls") {  // scoreurls <now>: one "league group url" per line
      long long now;
      in >> now;
      std::string out;
      for (int i = 0; settings.sports && i < settings.followCount; i++) {
        const Follow &f = settings.follows[i];
        std::string entry = std::to_string(f.league) + " " + std::to_string(f.group) + " " +
                            scoreboardUrl(f.league, f.group, sportsDay(now)) + "\n";
        if (out.find(entry) == std::string::npos) out += entry;
      }
      reply(true, out);
    } else if (command == "scores") {  // scores <now> <all 0|1> then "league group file" for each
      long long now;
      int all, league, group;
      std::string path;
      std::vector<Game> found;
      bool ok = true;
      in >> now >> all;
      while (in >> league >> group >> path) {
        FileReader reader(path);
        ok &= readScoreboard(reader, [&](Game &g) {
          g.league = league;
          g.group = group;
          g.day = sportsDay(now);
          g.fetchedAt = millis();
          if (all || isFollowed(g, settings)) addGame(found, g);
        });
      }
      sortGames(found);
      keepFouls(games, found);
      if (ok) {
        findScores(games, found, celebrations);
        games = found;
      }
      reply(ok, std::to_string(found.size()));
    } else if (command == "foulsurl") {  // the next live basketball game's "id url"
      Game *next = nextForFouls(games);
      reply(next, next ? std::to_string(next->id) + " " + summaryUrl(*next).c_str() : std::string());
    } else if (command == "fouls") {  // fouls <id> <file>
      uint32_t id;
      std::string path;
      in >> id >> path;
      bool ok = false;
      for (Game &g : games) {
        if (g.id != id) continue;
        FileReader reader(path);
        std::vector<Basket> baskets;
        ok = readPlays(reader, g, baskets);
        playsRead(g, ok, baskets);
        addBaskets(g, baskets, celebrations);
      }
      reply(ok, "");
    } else if (command == "wheel") {  // wheel <now> <WheelKeys that are down>
      long long now;
      int keys = 0;
      in >> now >> keys;
      updateWheel(now);  // accept the keys so far
      wheelKeys = keys;
      updateWheel(now);
      reply(true, "");
    } else if (command == "frame") {  // frame <now>: 64x32 RGB565 pixels
      long long seconds;
      in >> seconds;
      time_t now = seconds;
      tm t;
      localtime_r(&now, &t);
      updateWheel(now);
      showScreen(t, now);
      reply(true, std::string((const char *)canvas.getBuffer(), 64 * 32 * 2));
    } else {
      reply(false, "unknown command");
    }
  }
}
