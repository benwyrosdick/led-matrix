"""Runs the clock on this computer, with its real settings page and drawing code.

    python3 tools/simulator/serve.py        then open http://localhost:8032

Needs g++ and the libraries PlatformIO downloads (run `pio pkg install` once).
Changes to web/ show up on reload; restart it after changing anything in src/.
"""
import argparse
import io
import json
import subprocess
import sys
import threading
import time
import wave
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.request import urlopen

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
SOUND_RATE = 16000  # as in src/effects.h
WORK = ROOT / ".pio" / "simulator"
LEAGUES = {"cfb": 0, "mbb": 1, "wbb": 2, "nfl": 3, "nba": 4, "mlb": 5, "cbase": 6}  # positions in LEAGUES in src/sports.h

WEATHER = {  # name -> (label, WMO weather code, daytime)
    "sun": ("Sunny", 0, 1), "moon": ("Clear night", 0, 0), "partly": ("Partly cloudy", 2, 1),
    "cloud": ("Cloudy", 3, 1), "fog": ("Fog", 45, 1), "rain": ("Rain", 61, 1),
    "snow": ("Snow", 73, 1), "storm": ("Thunderstorm", 95, 1),
}


def team(id, abbr, color, score, rank=99, record="8-4"):
    return {"id": str(id), "score": str(score), "curatedRank": {"current": rank}, "records": [{"summary": record}],
            "team": {"abbreviation": abbr, "color": color}}


def inning(half, balls=None, strikes=0, outs=0, on="", batter=""):
    """What baseball adds to a game: the half inning, and unless it's between innings, the count and who is on base."""
    situation = None if balls is None else {
        "balls": balls, "strikes": strikes, "outs": outs, "batter": {"athlete": {"shortName": batter}},
        "onFirst": "1" in on, "onSecond": "2" in on, "onThird": "3" in on}
    return {"half": half, "situation": situation}


def example(label, league, state, status, period, clock, away, home, situation=None, network="ESPN", half=""):
    return label, league, {
        "status": {"period": period, "displayClock": clock, "type": {"name": "STATUS_" + status, "state": state, "shortDetail": half}},
        "competitions": [{"timeValid": True, "broadcasts": [{"names": [network]}], "situation": situation,
                          "competitors": [{**home, "homeAway": "home"}, {**away, "homeAway": "away"}]}]}


def lou(score): return team(97, "LOU", "c9001f", score)
def aub(score): return team(2, "AUB", "002b5c", score, 23)
def msst(score): return team(344, "MSST", "5d1725", score, 7)
def ala(score): return team(333, "ALA", "9e1b32", score, 9, "12-1")
def d2(score): return team(999999, "GVSU", "0065a4", score, record="7-3")
def kc(score): return team(12, "KC", "e31837", score, record="11-4")
def buf(score): return team(2, "BUF", "00338d", score, record="12-3")
def bos(score): return team(2, "BOS", "008348", score, record="24-8")
def okc(score): return team(25, "OKC", "007ac1", score, record="27-5")
def phi(score): return team(22, "PHI", "e81828", score, record="58-41") | {"hits": 8, "errors": 1}
def atl(score): return team(15, "ATL", "0c2340", score, record="61-38") | {"hits": 11, "errors": 0}
def uga(score): return team(78, "UGA", "ba0c2f", score, 12, "31-9") | {"hits": 9, "errors": 2}
def aubase(score): return team(55, "AUB", "182942", score, 4, "33-7") | {"hits": 12, "errors": 0}
def ill(score): return team(356, "ILL", "ff5f05", score, 1, "12-0")


FOULS = {"hoops": (8, 11), "hoopsend": (6, 7), "hoopsot": (9, 10), "hoopshalf": (6, 8), "hoopsdelay": (2, 1), "women": (3, 5), "nba": (5, 3), "nbaot": (2, 4)}  # away and home, this period

EXAMPLES = {
    "upcoming": example("Football: upcoming", "cfb", "pre", "SCHEDULED", 0, "0:00", lou(0), aub(0)),
    "nologo": example("Football: team without a logo", "cfb", "pre", "SCHEDULED", 0, "0:00", d2(0), ala(0), network="SEC Network"),
    "live": example("Football: live", "cfb", "in", "IN_PROGRESS", 3, "14:32", lou(21), aub(24),
                    {"possession": "2", "down": 3, "distance": 10, "yardLine": 38, "shortDownDistanceText": "3rd & 10"}),
    "goal": example("Football: first and goal", "cfb", "in", "IN_PROGRESS", 4, "0:48", lou(27), aub(24),
                    {"possession": "97", "down": 1, "distance": 4, "yardLine": 4, "shortDownDistanceText": "1st & Goal"}),
    "own": example("Football: backed up", "cfb", "in", "IN_PROGRESS", 1, "9:05", lou(0), msst(7),
                   {"possession": "97", "down": 2, "distance": 12, "yardLine": 97, "shortDownDistanceText": "2nd & 12"}),
    "half": example("Football: halftime", "cfb", "in", "HALFTIME", 2, "0:00", lou(14), aub(17)),
    "ot": example("Football: double overtime", "cfb", "in", "IN_PROGRESS", 6, "0:00", lou(34), aub(34)),
    "delay": example("Football: delayed", "cfb", "in", "DELAYED", 2, "8:11", lou(10), aub(7)),
    "final": example("Football: final", "cfb", "post", "FINAL", 4, "0:00", lou(27), aub(31)),
    "ppd": example("Football: postponed", "cfb", "post", "POSTPONED", 0, "0:00", lou(0), aub(0)),
    "hoops": example("Basketball: live", "mbb", "in", "IN_PROGRESS", 2, "12:07", ala(58), ill(61), network="FS1"),
    "hoopshalf": example("Basketball: halftime", "mbb", "in", "HALFTIME", 1, "0:00", ala(31), ill(28), network="FS1"),
    "hoopsot": example("Basketball: overtime", "mbb", "in", "IN_PROGRESS", 3, "3:31", ala(99), ill(101), network="ESPN2"),
    "hoopsend": example("Basketball: last minute", "mbb", "in", "IN_PROGRESS", 2, "45.2", ala(99), ill(101), network="ESPN+"),
    "hoopsfinal": example("Basketball: overtime final", "mbb", "post", "FINAL", 3, "0:00", ala(104), ill(102), network="FS1"),
    "hoopsend1": example("Basketball: end of quarter", "wbb", "in", "END_PERIOD", 1, "0:00", ala(18), aub(20), network="SEC Network"),
    "hoopsdelay": example("Basketball: delayed", "mbb", "in", "DELAYED", 2, "14:20", ala(100), ill(101), network="FS1"),
    "women": example("Women's basketball: live", "wbb", "in", "IN_PROGRESS", 3, "5:20", ala(48), aub(51), network="SEC Network"),
    "nflup": example("NFL: upcoming", "nfl", "pre", "SCHEDULED", 0, "0:00", buf(0), kc(0), network="Prime Video"),
    "nfl": example("NFL: live", "nfl", "in", "IN_PROGRESS", 4, "1:52", buf(24), kc(27),
                   {"possession": "2", "down": 3, "distance": 6, "yardLine": 44, "shortDownDistanceText": "3rd & 6"}),
    "nflot": example("NFL: overtime", "nfl", "in", "IN_PROGRESS", 5, "7:31", buf(27), kc(27),
                     {"possession": "12", "down": 1, "distance": 10, "yardLine": 35, "shortDownDistanceText": "1st & 10"}),
    "nbaup": example("NBA: upcoming", "nba", "pre", "SCHEDULED", 0, "0:00", bos(0), okc(0), network="NBA TV"),
    "nba": example("NBA: live", "nba", "in", "IN_PROGRESS", 3, "4:08", bos(88), okc(91), network="ESPN"),
    "nbaot": example("NBA: overtime", "nba", "in", "IN_PROGRESS", 5, "2:15", bos(118), okc(121), network="NBA TV"),
    "nbafinal": example("NBA: final", "nba", "post", "FINAL", 4, "0.0", bos(112), okc(121)),
    "mlbup": example("MLB: upcoming", "mlb", "pre", "SCHEDULED", 0, "0:00", phi(0), atl(0), network="MLB Net"),
    "mlb": example("MLB: live", "mlb", "in", "IN_PROGRESS", 7, "0:00", phi(3), atl(5), **inning("Bot 7th", 2, 1, 1, "13", "M. Olson")),
    "mlbextra": example("MLB: bases loaded in extra innings", "mlb", "in", "IN_PROGRESS", 11, "0:00", phi(12), atl(12),
                        network="MLB.TV", **inning("Top 11th", 3, 2, 2, "123", "K. Schwarber")),
    "mlbmid": example("MLB: between innings", "mlb", "in", "IN_PROGRESS", 7, "0:00", phi(3), atl(5), **inning("Mid 7th")),
    "mlbrain": example("MLB: rain delay", "mlb", "in", "RAIN_DELAY", 5, "0:00", phi(3), atl(2), **inning("Rain Delay, Top 5th")),
    "mlbfinal": example("MLB: final", "mlb", "post", "FINAL", 9, "0:00", phi(3), atl(7)),
    "mlbfinal11": example("MLB: final in extra innings", "mlb", "post", "FINAL", 11, "0:00", phi(11), atl(12)),
    "cbaseup": example("College baseball: upcoming", "cbase", "pre", "SCHEDULED", 0, "0:00", uga(0), aubase(0), network="SEC Network"),
    "cbase": example("College baseball: live", "cbase", "in", "IN_PROGRESS", 4, "0:00", uga(2), aubase(6),
                     network="SEC Network", **inning("Bot 4th", 1, 2, 0, "2", "C. Martinez Jr.")),
    "cbaseplain": example("College baseball: live without a count", "cbase", "in", "IN_PROGRESS", 4, "0:00", uga(2), aubase(6),
                          network="ESPN+", **inning("Top 4th")),
    "cbasefinal": example("College baseball: final after 7", "cbase", "post", "FINAL", 7, "0:00", uga(2), aubase(12)),
}


# name -> (label, score before, score after). Each update plays the animation again.
SCORING = {
    "td": ("Football: touchdown", 14, 20), "pat": ("Football: extra point", 20, 21),
    "fg": ("Football: field goal", 21, 24), "tdpat": ("Football: touchdown and extra point", 14, 21),
    "td2": ("Football: touchdown and two points", 14, 22),
}

BASKETS = {  # name -> (label, points for each new shot)
    "ft": ("Basketball: free throws", [1, 1]), "two": ("Basketball: two points", [2]), "three": ("Basketball: three points", [3]),
}

HOMERS = {"homer": ("Baseball: home run", 2), "slam": ("Baseball: grand slam", 4)}  # name -> (label, runs)


def scoring(name, after):
    if name in HOMERS:
        label, runs = HOMERS[name]
        return example(label, "cbase", "in", "IN_PROGRESS", 4, "0:00", uga(2), aubase(5 + runs * after), **inning("Bot 4th", 0, 0, 1))
    if name in BASKETS:
        label, shots = BASKETS[name]
        return example(label, "mbb", "in", "IN_PROGRESS", 2, "8:15", aub(64 + sum(shots) * after), ill(66), network="SEC Network")
    label, *scores = SCORING[name]
    return example(label, "cfb", "in", "IN_PROGRESS", 3, "6:41", lou(17), aub(scores[after]),
                   {"possession": "97", "down": 1, "distance": 10, "yardLine": 75, "shortDownDistanceText": "1st & 10"})


IDS = {name: i + 1 for i, name in enumerate([*EXAMPLES, *SCORING, *BASKETS, *HOMERS])}


def build():
    libs = ROOT / ".pio" / "libdeps" / "clock"
    gfx = next(iter(libs.glob("**/Adafruit_GFX.cpp")), None)
    arduino_json = next(iter(libs.glob("ArduinoJson/src/ArduinoJson.h")), None)
    if not gfx or not arduino_json:
        sys.exit("The libraries aren't downloaded yet. Run: pio pkg install")
    WORK.mkdir(parents=True, exist_ok=True)
    print("Building the simulator...")
    flags = [f"-DARDUINOJSON_ENABLE_{x}=0" for x in ("ARDUINO_STRING", "ARDUINO_STREAM", "ARDUINO_PRINT", "PROGMEM")]
    result = subprocess.run(["g++", "-std=gnu++17", "-O1", "-w", *flags, "-include", "Arduino.h", f"-I{HERE / 'shim'}",
                             f"-I{ROOT / 'src'}", f"-Wa,-I{ROOT / 'src'}", f"-I{gfx.parent}", f"-I{arduino_json.parent}",
                             str(HERE / "sim.cpp"), str(gfx), "-o", str(WORK / "sim")])
    if result.returncode:
        sys.exit("The simulator didn't compile.")


class Simulator:
    def __init__(self):
        self.lock = threading.RLock()
        self.process = subprocess.Popen([WORK / "sim"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.games, self.weather, self.shift = "real", "real", 0
        self.real_weather, self.note = None, ""
        self.sounds, self.new_sound = [], threading.Condition()  # every "kind volume" so far
        self.saved = WORK / "settings.json"
        if self.saved.exists():
            ok, error = self.run("settings " + self.saved.read_text())
            if not ok:
                print("Ignoring saved settings:", error.decode())

    def run(self, command):
        with self.lock:
            self.process.stdin.write(command.encode() + b"\n")
            self.process.stdin.flush()
            ok, size = self.process.stdout.readline().split()
            return ok == b"1", self.process.stdout.read(int(size))

    def now(self):
        return int(time.time() + self.shift)

    def settings(self, changes=None):
        with self.lock:
            ok, body = self.run("settings " + json.dumps(changes or {}))
            if ok and changes:
                self.saved.write_bytes(body)
            return ok, body

    def load_weather(self):
        if self.weather == "real":
            path = WORK / "weather.json"
            path.write_bytes(urlopen(self.run("weatherurl")[1].decode(), timeout=10).read())
            self.real_weather = json.loads(path.read_text())
        else:
            _, code, day = WEATHER[self.weather]
            made_up = {"current": {"temperature_2m": 38}, "daily": {"temperature_2m_max": [52], "temperature_2m_min": [29],
                       "sunrise": ["2026-01-01T06:50"], "sunset": ["2026-01-01T16:48"]}}
            data = json.loads(json.dumps(self.real_weather or made_up))
            data["current"].update(weather_code=code, is_day=day)
            path = WORK / "weather-example.json"
            path.write_text(json.dumps(data))
        self.run(f"weather {path}")

    def write_examples(self, now, chosen):
        start = datetime.fromtimestamp(now // 3600 * 3600 + 7200, timezone.utc).strftime("%Y-%m-%dT%H:%MZ")
        files = []
        for league, number in LEAGUES.items():
            events = [{"id": str(IDS[name]), "date": start, **event} for name, (_, l, event) in chosen.items() if l == league]
            path = WORK / f"example-{league}.json"
            path.write_text(json.dumps({"events": events}, separators=(",", ":")))
            files.append(f"{number} 0 {path}")
        return files

    def load_games(self):
        now, files = self.now(), []
        if self.games == "real":
            for line in self.run(f"scoreurls {now}")[1].decode().splitlines():
                league, group, url = line.split(" ", 2)
                path = WORK / f"scores-{league}-{group}.json"
                path.write_bytes(urlopen(url, timeout=20).read())
                files.append(f"{league} {group} {path}")
        elif self.games in SCORING | BASKETS | HOMERS:
            self.run(f"scores {now} 1")  # forget the last time
            self.run(f"scores {now} 1 " + " ".join(self.write_examples(now, {self.games: scoring(self.games, 0)})))
            files = self.write_examples(now, {self.games: scoring(self.games, 1)})
        else:
            files = self.write_examples(now, {k: e for k, e in EXAMPLES.items() if self.games in (k, "all")})
        ok, count = self.run(f"scores {now} {int(self.games != 'real')} " + " ".join(files))
        if not ok:
            raise ValueError("the scoreboard couldn't be read")
        self.load_fouls()
        return int(count)

    def load_fouls(self):
        if self.games in HOMERS:
            plays = [{"period": {"number": 3}, "scoringPlay": True, "text": "Cole singled to left, Smith scored.", "awayScore": 2, "homeScore": 5},
                     {"period": {"number": 4}, "scoringPlay": True, "text": "Jones homered to right.", "awayScore": 2, "homeScore": 5 + HOMERS[self.games][1]}]
            path = WORK / "example-plays.json"
            path.write_text(json.dumps({"plays": plays}, separators=(",", ":")))
            self.run(f"fouls {IDS[self.games]} {path}")
            return
        if self.games in BASKETS:
            half, score = {"period": {"number": 2}}, 64
            plays = [{**half, "type": {"text": "PersonalFoul"}, "team": {"id": side}} for side in ["2"] * 6 + ["356"] * 8]
            plays.append({**half, "scoringPlay": True, "scoreValue": 2, "awayScore": score, "homeScore": 66, "team": {"id": "356"}})
            new = []
            for value in BASKETS[self.games][1]:
                score += value
                new.append({**half, "scoringPlay": True, "scoreValue": value, "awayScore": score, "homeScore": 66, "team": {"id": "2"}})
            for shown in (plays, plays + new):
                path = WORK / "example-plays.json"
                path.write_text(json.dumps({"plays": shown}, separators=(",", ":")))
                self.run(f"fouls {IDS[self.games]} {path}")
            return
        if self.games != "real":
            for name, fouls in FOULS.items():
                if self.games not in (name, "all"):
                    continue
                event = EXAMPLES[name][2]
                sides = {c["homeAway"]: c["id"] for c in event["competitions"][0]["competitors"]}
                play = {"period": {"number": event["status"]["period"]}, "type": {"text": "PersonalFoul"}}
                plays = [{**play, "team": {"id": sides[side]}} for side, n in zip(("away", "home"), fouls) for _ in range(n)]
                path = WORK / "example-fouls.json"
                path.write_text(json.dumps({"plays": plays}, separators=(",", ":")))
                self.run(f"fouls {IDS[name]} {path}")
            return
        for _ in range(4):  # FOULS_PER_UPDATE in src/face.h
            ok, answer = self.run("foulsurl")
            if not ok:
                break
            game, url = answer.decode().split(" ")
            path = WORK / "fouls.json"
            path.write_bytes(urlopen(url, timeout=20).read())
            self.run(f"fouls {game} {path}")

    def refresh_forever(self):
        """Reloads when something relevant changes, or when it's time to check again."""
        weather_key = games_key = None
        weather_at = games_at = 0
        known = None
        while True:
            try:
                key = (self.weather, self.run("weatherurl")[1], self.run("weatherrequest")[1])
                if key != weather_key or time.time() > weather_at:
                    weather_key, weather_at = key, time.time() + 600
                    self.load_weather()
            except Exception as e:
                weather_at = time.time() + 30
                print("Weather failed:", e)
            try:
                body = self.settings()[1]
                if known and body != known:  # the wheel can change them too
                    self.saved.write_bytes(body)
                known = body
                s = json.loads(body)
                key = (self.games, self.run(f"scoreurls {self.now()}")[1], json.dumps(s["follows"]), s["sports"], self.shift)
                if key != games_key or time.time() > games_at:
                    games_key, games_at = key, time.time() + 30
                    count = self.load_games()
                    self.note = ("Set Mode to Sports scores to see games." if not s["sports"]
                                 else "Showing example games." if self.games != "real"
                                 else "Add a team under Sports to see its games." if not s["follows"]
                                 else f"{count} game{'' if count == 1 else 's'} that day.")
            except Exception as e:
                games_at = time.time() + 30
                self.note = "Couldn't load the scores. Trying again soon."
                print("Scores failed:", e)
            time.sleep(0.3)

    def frame(self):
        with self.lock:
            pixels = self.run(f"frame {self.now()}")[1]
            started = self.run("sounds")[1].decode().splitlines()
        if started:
            self.play(*started)
        return pixels

    def play(self, *sounds):
        with self.new_sound:
            self.sounds += sounds
            self.new_sound.notify_all()

    def sound_file(self, kind):
        ok, samples = self.run(f"sound {kind}")
        if not ok:
            return None
        file = io.BytesIO()
        with wave.open(file, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(SOUND_RATE)
            w.writeframes(samples)
        return file.getvalue()

    def silent_because(self):
        """Why a scoring example has no sound, following wantsSound in src/face.h."""
        s = json.loads(self.settings()[1])
        if self.games not in SCORING | BASKETS | HOMERS or not s["sports"]:
            return ""
        hour = int(self.run(f"local {self.now()}")[1].decode()[11:13])
        league, auburn = ("cbase", 55) if self.games in HOMERS else ("mbb", 2) if self.games in BASKETS else ("cfb", 2)
        if not s["sounds"]:
            return " To hear it, turn on Play sounds for scores."
        if s["quietAtNight"] and (hour >= 22 or hour < 7):
            return " It's silent because of the quiet hours."
        if not s["soundsForAll"] and not any(f["kind"] == "team" and f["id"] == auburn and f["league"] == league for f in s["follows"]):
            return " To hear it, add Auburn under Sports or play sounds for every score."
        return ""

    def state(self):
        return {"games": self.games, "weather": self.weather, "time": self.run(f"local {self.now()}")[1].decode(), "shifted": self.shift != 0,
                "brightness": int(self.run(f"brightness {self.now()}")[1]), "note": self.note + self.silent_because(),
                "gameOptions": [["real", "Real scores"], ["all", "Every example"]] + [[k, v[0]] for k, v in (EXAMPLES | SCORING | BASKETS | HOMERS).items()],
                "weatherOptions": [["real", "Real weather"]] + [[k, v[0]] for k, v in WEATHER.items()]}

    def change(self, changes):
        if changes.get("games") in ("real", "all", *IDS):
            self.games = changes["games"]
        if changes.get("weather") in ("real", *WEATHER):
            self.weather = changes["weather"]
        if "time" in changes:
            ok, epoch = self.run(f"epoch {changes['time']}") if changes["time"] else (True, None)
            if ok:
                self.shift = int(epoch) - int(time.time()) if epoch else 0


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def answer(self, status, kind, body):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def send_settings(self, result):
        ok, body = result
        if ok:
            self.answer(200, "application/json", b'{"version":0,"speaker":true,"settings":' + body + b"}")
        else:
            self.answer(400, "text/plain", body)

    def stream_sounds(self):
        """Tells the page about each sound as it starts, for as long as it's open."""
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        sent = len(sim.sounds)
        try:
            while True:
                with sim.new_sound:
                    sim.new_sound.wait_for(lambda: len(sim.sounds) > sent, timeout=10)
                    new = sim.sounds[sent:]
                sent += len(new)
                self.wfile.write("".join(f"data: {s}\n\n" for s in new).encode() or b":\n\n")
                self.wfile.flush()
        except OSError:  # the page was closed
            pass

    def do_GET(self):
        if self.path == "/":
            page = (ROOT / "web" / "index.html").read_text()
            marker = '<div id="settings" hidden>'
            page = page.replace(marker, (HERE / "panel.html").read_text() + marker, 1)
            page = page.replace("setTimeout(drawScreen, 500)", "setTimeout(drawScreen, 50)")  # smooth animations
            self.answer(200, "text/html", page.encode())
        elif self.path in ("/teams.json", "/timezones.json"):
            self.answer(200, "application/json", (ROOT / "web" / self.path[1:]).read_bytes())
        elif self.path == "/api/settings":
            self.send_settings(sim.settings())
        elif self.path == "/api/screen":
            self.answer(200, "application/octet-stream", sim.frame())
        elif self.path == "/sim/sounds":
            self.stream_sounds()
        elif self.path.startswith("/sim/sound/") and self.path[11:].isdigit() and (sound := sim.sound_file(self.path[11:])):
            self.answer(200, "audio/wav", sound)
        elif self.path == "/sim":
            self.answer(200, "application/json", json.dumps(sim.state()).encode())
        else:
            self.answer(404, "text/plain", b"not found")

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == "/api/settings":
            self.send_settings(sim.settings(body))
        elif self.path == "/api/sound":
            kind = body.get("kind")
            if not isinstance(kind, int) or not sim.run(f"sound {kind}")[0]:
                return self.answer(400, "text/plain", b"unknown sound")
            sim.play(f"{kind} {json.loads(sim.settings()[1])['volume']}")
            self.answer(200, "application/json", b"{}")
        elif self.path == "/sim/wheel":
            sim.run(f"wheel {sim.now()} {int(body['keys'])}")
            self.answer(200, "application/json", b"{}")
        elif self.path == "/sim":
            sim.change(body)
            self.answer(200, "application/json", json.dumps(sim.state()).encode())
        else:
            self.answer(404, "text/plain", b"not found")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Run the clock on this computer.")
    parser.add_argument("--port", type=int, default=8032)
    port = parser.parse_args().port
    try:
        server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    except OSError as e:
        sys.exit(f"Can't use port {port} ({e.strerror}). Try another with --port.")
    build()
    sim = Simulator()
    threading.Thread(target=sim.refresh_forever, daemon=True).start()
    print(f"Open http://localhost:{port} (Ctrl+C to stop)")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
