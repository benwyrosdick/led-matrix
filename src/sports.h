#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <algorithm>
#include <time.h>
#include <vector>

// Reads ESPN's public scoreboard feed. It is unofficial, so it could change.

struct League {
  const char *key;       // used in the settings
  const char *path;      // in ESPN's address
  int periods;           // in regulation
  const char *periodPrefix;  // "Q" for Q1..Q4, "H" for 1H and 2H, none for innings
  bool pro;
  int logos;             // added to team ids in logos.bin, since leagues reuse each other's ids
};
const League LEAGUES[] = {
  {"cfb", "football/college-football", 4, "Q", false, 0},
  {"mbb", "basketball/mens-college-basketball", 2, "H", false, 0},
  {"wbb", "basketball/womens-college-basketball", 4, "Q", false, 0},
  {"nfl", "football/nfl", 4, "Q", true, 1000000},
  {"nba", "basketball/nba", 4, "Q", true, 2000000},
  {"mlb", "baseball/mlb", 9, "", true, 3000000},
  {"cbase", "baseball/college-baseball", 9, "", false, 4000000},
};
const int LEAGUE_COUNT = sizeof LEAGUES / sizeof LEAGUES[0];

inline int findLeague(const char *key) {
  for (int i = 0; i < LEAGUE_COUNT; i++) {
    if (key && strcmp(LEAGUES[i].key, key) == 0) return i;
  }
  return -1;
}

struct Team {
  int id = 0;
  char abbr[6] = "";
  char record[8] = "";
  uint32_t color = 0, altColor = 0;  // 0xRRGGBB
  int rank = 0;        // 0 when not in the top 25
  int score = 0;
  int hits = -1, errors = 0;  // baseball only, hits are -1 if unknown
};

enum GamePhase { LIVE, UPCOMING, FINISHED };  // in the order they are shown

struct Game {
  uint32_t id = 0;
  int league = 0, group = 0;
  int32_t day = 0;
  time_t start = 0;
  bool timeKnown = true;
  bool playoff = false;     // College Football Playoff
  bool postseason = false;  // for the pros this is the playoffs, but for colleges also the bowls
  GamePhase phase = UPCOMING;
  int period = 0;
  char clock[8] = "";
  char status[24] = "";     // ESPN's name, without STATUS_
  char network[7] = "";
  Team away, home;
  int possession = 0;       // team id, football only
  int down = 0, distance = 0;
  bool goalToGo = false;
  int ball = -1;            // yards from the away team's goal line, -1 if unknown
  uint32_t fetchedAt = 0;   // millis()
  // Basketball team fouls, counted from the play-by-play
  int awayFouls = 0, homeFouls = 0;
  int awayLateFouls = 0, homeLateFouls = 0;  // in the last two minutes, NBA only
  int foulPeriod = 0;       // the period they were counted for, 0 if unknown
  uint32_t foulsAt = 0, foulsTriedAt = 0;  // millis()
  int playsPoints = -1;     // both teams' points in the plays read so far, -1 before any
  // Baseball
  enum Half { NO_HALF, TOP, MIDDLE, BOTTOM, END } half = NO_HALF;
  int balls = 0, strikes = 0, outs = -1;  // outs are -1 if the feed has no count
  bool onBase[3] = {false, false, false};
  char batter[16] = "";
  uint32_t runsAt = 0;      // millis() when the score last went up
  // Football scoring, worked out by comparing updates
  int awayBest = 0, homeBest = 0;  // the highest scores seen
  int touchdownBy = 0;      // team id, while its extra point is still to come
};

inline void copyText(char *to, size_t size, const char *from) { snprintf(to, size, "%s", from ? from : ""); }

inline int32_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  int era = y / 400, yoe = y - era * 400;
  int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

// "2026-12-30T16:30Z"
inline time_t parseUtc(const char *iso) {
  int y, mo, d, h, mi;
  if (!iso || sscanf(iso, "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5) return 0;
  return (time_t)daysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60;
}

// ESPN files games under the US Eastern date. The day changes around 4 AM
// Eastern, so late games and last night's results stay up until then.
inline int32_t sportsDay(time_t now) { return (now - 9 * 3600) / 86400; }

inline void formatDay(int32_t day, char *buf, size_t size) {
  time_t noon = (time_t)day * 86400 + 43200;
  tm t;
  gmtime_r(&noon, &t);
  strftime(buf, size, "%Y%m%d", &t);
}

inline void shortNetwork(char *to, size_t size, const char *name) {
  if (!name) name = "";
  if (strcmp(name, "SEC Network") == 0) name = "SECN";
  else if (strcmp(name, "ACC Network") == 0) name = "ACCN";
  else if (strcmp(name, "USA Net") == 0) name = "USA";
  else if (strcmp(name, "Peacock") == 0) name = "PCOCK";
  else if (strcmp(name, "Prime Video") == 0) name = "PRIME";
  else if (strcmp(name, "NFL Network") == 0 || strcmp(name, "NFL Net") == 0) name = "NFLN";
  else if (strcmp(name, "NBA TV") == 0) name = "NBATV";
  else if (strcmp(name, "MLB Network") == 0 || strcmp(name, "MLB Net") == 0) name = "MLBN";
  else if (strcmp(name, "ESPN Unlmtd") == 0) name = "ESPN";
  if (strlen(name) >= size) name = "";  // too long for the panel
  size_t i = 0;
  for (; name[i]; i++) to[i] = toupper((unsigned char)name[i]);
  to[i] = 0;
}

// "R. Acuña Jr." -> "ACUNA", since the panel's letters have no accents
inline void lastName(char *to, size_t size, const char *name) {
  const char *from = name ? strstr(name, ". ") : nullptr;
  from = from ? from + 2 : name ? name : "";
  static const char PLAIN[] = "AAAAAAACEEEEIIIIDNOOOOOXOUUUUYTSAAAAAAACEEEEIIIIDNOOOOOXOUUUUYTY";  // U+00C0 to U+00FF
  size_t n = 0;
  for (; *from && n + 1 < size; from++) {
    uint8_t c = *from, next = from[1];
    if (c == 0xC3 && next >= 0x80 && next < 0xC0) to[n++] = PLAIN[next - 0x80];
    if (c < 0x80) to[n++] = toupper(c);
  }
  to[n] = 0;
  for (const char *suffix : {" JR.", " SR.", " II", " III", " IV"}) {
    size_t length = strlen(suffix);
    if (n > length && strcmp(to + n - length, suffix) == 0) to[n - length] = 0;
  }
}

// From text like "Top 5th", "Bot 5th", "Mid 5th" or "Rain Delay, Top 5th"
inline Game::Half readHalf(const char *text) {
  struct { const char *word; Game::Half half; } const WORDS[] = {
    {"Top", Game::TOP}, {"Mid", Game::MIDDLE}, {"Bot", Game::BOTTOM}, {"End", Game::END}};
  for (auto &w : WORDS) {
    if (strstr(text, w.word)) return w.half;
  }
  return Game::NO_HALF;
}

inline JsonDocument eventFilter() {
  JsonDocument f;
  f["id"] = f["date"] = f["season"]["type"] = true;
  f["status"]["period"] = f["status"]["displayClock"] = true;
  f["status"]["type"]["name"] = f["status"]["type"]["state"] = f["status"]["type"]["shortDetail"] = true;
  JsonObject c = f["competitions"][0].to<JsonObject>();
  c["timeValid"] = c["broadcasts"][0]["names"] = c["broadcasts"][0]["market"] = c["notes"][0]["headline"] = true;
  for (const char *k : {"possession", "down", "distance", "yardLine", "shortDownDistanceText",
                        "balls", "strikes", "outs", "onFirst", "onSecond", "onThird"}) c["situation"][k] = true;
  c["situation"]["batter"]["athlete"]["shortName"] = true;
  JsonObject t = c["competitors"][0].to<JsonObject>();
  t["id"] = t["homeAway"] = t["score"] = t["hits"] = t["errors"] = t["curatedRank"]["current"] = t["records"][0]["summary"] = true;
  t["team"]["abbreviation"] = t["team"]["color"] = t["team"]["alternateColor"] = true;
  return f;
}

inline bool readGame(JsonObjectConst e, Game &g) {
  JsonObjectConst c = e["competitions"][0];
  g.id = strtoul(e["id"] | "0", nullptr, 10);
  g.start = parseUtc(e["date"]);
  g.timeKnown = c["timeValid"] | true;
  for (JsonObjectConst note : c["notes"].as<JsonArrayConst>()) {  // like "College Football Playoff Semifinal at the ..."
    if (strncmp(note["headline"] | "", "College Football Playoff", 24) == 0) g.playoff = true;
  }
  int season = e["season"]["type"] | 0;
  g.postseason = season == 3 || season == 5;  // 5 is the NBA play-in
  const char *state = e["status"]["type"]["state"] | "pre";
  g.phase = strcmp(state, "in") == 0 ? LIVE : strcmp(state, "post") == 0 ? FINISHED : UPCOMING;
  const char *name = e["status"]["type"]["name"] | "";
  copyText(g.status, sizeof g.status, strncmp(name, "STATUS_", 7) == 0 ? name + 7 : name);
  g.period = e["status"]["period"] | 0;
  copyText(g.clock, sizeof g.clock, e["status"]["displayClock"]);
  const char *network = c["broadcasts"][0]["names"][0];
  for (JsonObjectConst b : c["broadcasts"].as<JsonArrayConst>()) {  // rather than a local channel
    if (strcmp(b["market"] | "", "national") != 0) continue;
    network = b["names"][0];
    break;
  }
  shortNetwork(g.network, sizeof g.network, network);
  g.possession = atoi(c["situation"]["possession"] | "0");
  g.down = c["situation"]["down"] | 0;
  g.distance = c["situation"]["distance"] | 0;
  g.goalToGo = strstr(c["situation"]["shortDownDistanceText"] | "", "Goal") != nullptr;
  int yardLine = c["situation"]["yardLine"] | -1;  // counted from the home goal line
  g.ball = yardLine > 0 && yardLine < 100 ? 100 - yardLine : -1;
  g.half = readHalf(e["status"]["type"]["shortDetail"] | "");
  JsonObjectConst situation = c["situation"];
  g.balls = std::min(situation["balls"] | 0, 3);  // it stays at 4 after a walk, until the next batter
  g.strikes = std::min(situation["strikes"] | 0, 2);
  g.outs = situation["outs"] | -1;
  const char *const BASES[] = {"onFirst", "onSecond", "onThird"};
  for (int i = 0; i < 3; i++) g.onBase[i] = situation[BASES[i]] | false;
  lastName(g.batter, sizeof g.batter, situation["batter"]["athlete"]["shortName"]);
  for (JsonObjectConst t : c["competitors"].as<JsonArrayConst>()) {
    Team &team = strcmp(t["homeAway"] | "", "home") == 0 ? g.home : g.away;
    team.id = atoi(t["id"] | "0");
    copyText(team.abbr, sizeof team.abbr, t["team"]["abbreviation"]);
    copyText(team.record, sizeof team.record, t["records"][0]["summary"]);
    team.color = strtoul(t["team"]["color"] | "404040", nullptr, 16);
    team.altColor = strtoul(t["team"]["alternateColor"] | "ffffff", nullptr, 16);
    int rank = t["curatedRank"]["current"] | 0;
    team.rank = rank >= 1 && rank <= 25 ? rank : 0;
    team.score = atoi(t["score"] | "0");
    team.hits = t["hits"] | -1;
    team.errors = t["errors"] | 0;
  }
  return g.id && g.home.id && g.away.id;
}

// Reads up to and including marker, or returns false if it isn't there
template <typename Reader>
bool skipPast(Reader &in, const char *marker) {
  for (size_t matched = 0; marker[matched];) {
    int c = in.read();
    if (c < 0) return false;
    matched = c == marker[matched] ? matched + 1 : c == marker[0] ? 1 : 0;
  }
  return true;
}

// Calls onGame for each game. A full scoreboard is far bigger than the ESP32's
// memory, so this reads one game at a time. Returns false if it was cut short.
// Reader needs read(), readBytes() and unread().
template <typename Reader, typename Callback>
bool readScoreboard(Reader &in, Callback onGame) {
  if (!skipPast(in, "\"events\":[")) return false;
  JsonDocument filter = eventFilter();
  for (;;) {
    int c = in.read();
    if (c < 0) return false;
    if (c == ']') return true;
    if (c != '{') continue;  // commas and spaces
    in.unread(c);
    JsonDocument doc;
    if (deserializeJson(doc, in, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(30))) return false;
    Game g;
    if (readGame(doc.as<JsonObjectConst>(), g)) onGame(g);
  }
}

// Under way, and not stopped for halftime or a delay
inline bool isPlaying(const Game &g) {
  return g.phase == LIVE && !strstr(g.status, "HALFTIME") && !strstr(g.status, "DELAY") && !strstr(g.status, "SUSPEND");
}

inline bool isBasketball(const Game &g) { return strstr(LEAGUES[g.league].path, "basketball/") != nullptr; }
inline bool isBaseball(const Game &g) { return strstr(LEAGUES[g.league].path, "baseball/") != nullptr; }

// Team fouls start over each period. College overtime continues the last one.
inline int foulPeriod(const Game &g) {
  if (LEAGUES[g.league].pro) return g.period;
  int last = LEAGUES[g.league].periods;
  return g.period < last ? g.period : last;
}

// A made basketball shot, several free throws in a row, or a home run
struct Shot {
  bool home;
  int value;  // 1 to 3 points, or 1 to 4 runs
  int count;
  int score;  // the team's, right after it
};

// Whether a play is a foul that counts towards the bonus
inline bool isTeamFoul(const Game &g, const char *type) {
  if (!strstr(type, "Foul")) return false;
  return !LEAGUES[g.league].pro || !(strstr(type, "Offensive") || strstr(type, "Technical") || strstr(type, "Double"));
}

// Calls onPlay for each play in a game summary. Returns false if there is no
// play-by-play or it was cut short.
template <typename Reader, typename Callback>
bool forEachPlay(Reader &in, const JsonDocument &filter, Callback onPlay) {
  for (bool found = false; !found;) {  // video clips have a short "plays" list too
    if (!skipPast(in, "\"plays\":[")) return false;
    for (;;) {
      int c = in.read();
      if (c < 0) return false;
      if (c == ']') break;
      if (c != '{') continue;
      in.unread(c);
      JsonDocument play;
      if (deserializeJson(play, in, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(30))) return false;
      if (!(play["period"]["number"] | 0)) continue;
      found = true;
      onPlay(play.as<JsonObjectConst>());
    }
  }
  return true;
}

// Adds the home runs since the last time. Returns false as above.
template <typename Reader>
bool readHomeRuns(Reader &in, Game &g, std::vector<Shot> &homeRuns) {
  JsonDocument filter;
  filter["period"]["number"] = filter["text"] = true;
  filter["scoringPlay"] = filter["awayScore"] = filter["homeScore"] = true;
  std::vector<Shot> found;
  int points = std::max(0, g.playsPoints), away = 0, home = 0;
  bool ok = forEachPlay(in, filter, [&](JsonObjectConst play) {
    int awayScore = play["awayScore"] | 0, homeScore = play["homeScore"] | 0;
    // The pitch before it has the new score too, but not what happened
    if (!(play["scoringPlay"] | false) || awayScore + homeScore <= away + home) return;
    int awayRuns = awayScore - away, homeRuns = homeScore - home;
    away = awayScore;
    home = homeScore;
    if (away + home <= points) return;
    points = away + home;
    bool atHome = homeRuns > awayRuns;
    // Like "Olson homered to right (412 feet), Riley scored." or "hits an inside-the-park
    // home run". Colleges have no better sign than this.
    const char *text = play["text"] | "";
    if (strstr(text, " homered") || strstr(text, " home run")) found.push_back({atHome, atHome ? homeRuns : awayRuns, 1, atHome ? home : away});
  });
  if (!ok) return false;
  g.playsPoints = points;
  homeRuns.insert(homeRuns.end(), found.begin(), found.end());
  return true;
}

// Counts both teams' fouls this period from a game summary, and adds the
// baskets since the last time. Returns false, and leaves the game alone, if
// there is no play-by-play or it was cut short.
template <typename Reader>
bool readBaskets(Reader &in, Game &g, std::vector<Shot> &baskets) {
  JsonDocument filter;
  filter["period"]["number"] = filter["type"]["text"] = filter["team"]["id"] = true;
  filter["clock"]["displayValue"] = true;
  filter["scoringPlay"] = filter["scoreValue"] = filter["awayScore"] = filter["homeScore"] = true;
  std::vector<Shot> made;
  int points = std::max(0, g.playsPoints);
  int away = 0, home = 0, awayLate = 0, homeLate = 0, period = foulPeriod(g);
  bool ok = forEachPlay(in, filter, [&](JsonObjectConst play) {
    int team = atoi(play["team"]["id"] | "0");
    int awayScore = play["awayScore"] | 0, homeScore = play["homeScore"] | 0, value = play["scoreValue"] | 0;
    // Plays aren't numbered in order, but the points only go up
    if ((play["scoringPlay"] | false) && awayScore + homeScore > points) {
      points = awayScore + homeScore;
      bool atHome = team == g.home.id;
      if (g.playsPoints >= 0 && value >= 1 && value <= 3 && (atHome || team == g.away.id)) {
        int score = atHome ? homeScore : awayScore;
        if (value == 1 && !made.empty() && made.back().value == 1 && made.back().home == atHome) {
          made.back().count++;
          made.back().score = score;
        } else {
          made.push_back({atHome, value, 1, score});
        }
      }
    }
    Game at = g;
    at.period = play["period"]["number"];
    if (foulPeriod(at) != period || !isTeamFoul(g, play["type"]["text"] | "")) return;
    const char *clock = play["clock"]["displayValue"] | "12:00";  // under a minute it's like "24.6"
    bool late = !strchr(clock, ':') || atoi(clock) < 2 || strcmp(clock, "2:00") == 0;
    if (team == g.away.id) away++, awayLate += late;
    if (team == g.home.id) home++, homeLate += late;
  });
  if (!ok) return false;
  g.awayFouls = away;
  g.homeFouls = home;
  g.awayLateFouls = awayLate;
  g.homeLateFouls = homeLate;
  g.foulPeriod = period;
  g.playsPoints = g.phase == FINISHED ? std::max(points, g.away.score + g.home.score) : points;
  baskets.insert(baskets.end(), made.begin(), made.end());
  return true;
}

template <typename Reader>
bool readPlays(Reader &in, Game &g, std::vector<Shot> &shots) {
  return isBaseball(g) ? readHomeRuns(in, g, shots) : readBaskets(in, g, shots);
}

// What a team gets for its opponent's fouls: men shoot one-and-one from the
// 7th in a half and two from the 10th, women shoot two from the 5th in a quarter.
// The NBA is the same, but from the 4th in overtime, or the 2nd in the last two minutes.
inline const char *bonusText(const Game &g, bool home) {
  int opponentFouls = home ? g.awayFouls : g.homeFouls;
  if (LEAGUES[g.league].pro) {
    int late = home ? g.awayLateFouls : g.homeLateFouls;
    return opponentFouls >= (g.period > LEAGUES[g.league].periods ? 4 : 5) || late >= 2 ? "BONUS" : "";
  }
  if (LEAGUES[g.league].periods == 4) return opponentFouls >= 5 ? "BONUS" : "";
  return opponentFouls >= 10 ? "BONUS+" : opponentFouls >= 7 ? "BONUS" : "";
}

// "Q3", "2H", "OT", "2OT", or the inning
inline void periodLabel(const Game &g, char *buf, size_t size) {
  const League &l = LEAGUES[g.league];
  if (isBaseball(g)) {
    snprintf(buf, size, "%d", g.period);
    return;
  }
  int extra = g.period - l.periods;
  if (extra == 1) snprintf(buf, size, "OT");
  else if (extra > 1) snprintf(buf, size, "%dOT", extra);
  else if (l.periodPrefix[0] == 'H') snprintf(buf, size, "%dH", g.period);
  else snprintf(buf, size, "Q%d", g.period);
}

// The status line for anything but a game waiting to start
inline void statusText(const Game &g, char *buf, size_t size) {
  char period[8];
  periodLabel(g, period, sizeof period);
  if (strstr(g.status, "POSTPONED")) snprintf(buf, size, "PPD");
  else if (strstr(g.status, "CANCEL")) snprintf(buf, size, "CANCELED");
  else if (strstr(g.status, "DELAY")) snprintf(buf, size, "DELAYED");
  else if (strstr(g.status, "SUSPEND")) snprintf(buf, size, "SUSPENDED");
  else if (g.phase == FINISHED) {
    bool early = isBaseball(g) && g.period < LEAGUES[g.league].periods;  // rain, or a big lead
    if (early || g.period > LEAGUES[g.league].periods) snprintf(buf, size, "FINAL/%s", period);
    else snprintf(buf, size, "FINAL");
  }
  else if (strstr(g.status, "HALFTIME")) snprintf(buf, size, "HALFTIME");
  else if (strstr(g.status, "END_PERIOD")) snprintf(buf, size, "END %s", period);
  else if (!g.clock[0] || strcmp(g.clock, "0:00") == 0) snprintf(buf, size, "%s", period);
  else snprintf(buf, size, "%s %s", period, g.clock);
}
