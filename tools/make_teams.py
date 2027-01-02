"""Regenerates web/teams.json, the teams and conferences the settings page can search.

Run this each season, since teams change conference: python3 tools/make_teams.py
"""
import json
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from datetime import date, timedelta
from pathlib import Path
from urllib.request import urlopen

LEAGUES = {  # key -> (ESPN path, divisions); keys match LEAGUES in src/sports.h
    "cfb": ("football/college-football", [80, 81]),
    "mbb": ("basketball/mens-college-basketball", [50]),
    "wbb": ("basketball/womens-college-basketball", [50]),
}
PROS = {  # key -> (ESPN path, conferences by ESPN's group id). Group 0 is every game.
    "nfl": ("football/nfl", [[0, "All NFL games", ""], [8, "American Football Conference", "AFC"], [7, "National Football Conference", "NFC"]]),
    "nba": ("basketball/nba", [[0, "All NBA games", ""], [5, "Eastern Conference", "East"], [6, "Western Conference", "West"]]),
    "mlb": ("baseball/mlb", [[0, "All MLB games", ""], [7, "American League", "AL"], [8, "National League", "NL"]]),
}
# ESPN only covers some of college baseball. These are the conferences whose
# games it can be asked for by group id, found by trying them all.
BASEBALL = "baseball/college-baseball"
BASEBALL_CONFS = {27: "Southeastern Conference", 37: "Atlantic Coast Conference", 44: "Big 12 Conference", 48: "Big Ten Conference",
                  50: "Conference USA", 55: "West Coast Conference", 56: "Atlantic Sun Conference", 58: "American Conference",
                  61: "Sun Belt Conference", 68: "Big East Conference", 70: "Big West Conference", 72: "Coastal Athletic Association"}
SHORT = {
    "Southeastern Conference": "SEC", "Atlantic Coast Conference": "ACC", "Big Ten Conference": "B1G",
    "Conference USA": "CUSA", "Mid-American Conference": "MAC", "Mountain West Conference": "MWC",
    "Southwestern Athletic Conference": "SWAC", "Mid-Eastern Athletic Conference": "MEAC",
    "Coastal Athletic Association": "CAA", "Atlantic 10 Conference": "A-10", "West Coast Conference": "WCC",
    "Missouri Valley Conference": "MVC", "Missouri Valley Football Conference": "MVFC",
    "Ohio Valley Conference": "OVC", "Northeast Conference": "NEC", "Southern Conference": "SoCon",
    "United Athletic Conference": "UAC", "Atlantic Sun Conference": "ASUN",
}


def load(job):
    path, division = job
    url = f"https://site.api.espn.com/apis/v2/sports/{path}/standings?group={division}"
    return json.load(urlopen(url, timeout=60))["children"]


def entries(group):
    yield from group.get("standings", {}).get("entries", [])
    for child in group.get("children", []):
        yield from entries(child)


def college_baseball(year):
    """The schools with at least five games in ESPN's scores that spring. Most small ones are only there now and then."""
    days = [(date(year, 2, 10) + timedelta(n)).strftime("%Y%m%d") for n in range(112)]
    url = f"https://site.api.espn.com/apis/site/v2/sports/{BASEBALL}/scoreboard?limit=400&dates="
    played, teams, confs = Counter(), {}, {}
    with ThreadPoolExecutor(12) as pool:
        for events in pool.map(lambda day: json.load(urlopen(url + day, timeout=60))["events"], days):
            for team in (c["team"] for e in events for c in e["competitions"][0]["competitors"]):
                played[team["id"]] += 1
                teams[team["id"]] = team
    for group in BASEBALL_CONFS:  # only the biggest list their schools; the others' have to be picked from every game
        found = json.load(urlopen(f"https://site.api.espn.com/apis/v2/sports/{BASEBALL}/standings?group={group}", timeout=60))
        confs.update({e["team"]["id"]: group for e in entries(found)})
    return {"confs": [[id, name, SHORT.get(name, "")] for id, name in BASEBALL_CONFS.items()],
            "teams": [[int(id), t["displayName"], t.get("abbreviation", ""), confs.get(id, 0)] for id, t in teams.items() if played[id] >= 5]}


out = {}
jobs = [(key, path, d) for key, (path, divisions) in LEAGUES.items() for d in divisions]
with ThreadPoolExecutor() as pool:
    for (key, _, _), confs in zip(jobs, pool.map(load, [(p, d) for _, p, d in jobs])):
        league = out.setdefault(key, {"confs": [], "teams": []})
        for conf in confs:
            if "Independents" not in conf["name"]:
                league["confs"].append([int(conf["id"]), conf["name"], SHORT.get(conf["name"], "")])
            for e in entries(conf):
                t = e["team"]
                league["teams"].append([int(t["id"]), t["displayName"], t.get("abbreviation", ""), int(conf["id"])])
for key, (path, confs) in PROS.items():
    url = f"https://site.api.espn.com/apis/site/v2/sports/{path}/teams?limit=100"
    teams = json.load(urlopen(url, timeout=60))["sports"][0]["leagues"][0]["teams"]
    out[key] = {"confs": confs, "teams": [[int(t["team"]["id"]), t["team"]["displayName"], t["team"]["abbreviation"], 0] for t in teams]}
today = date.today()
out["cbase"] = college_baseball(today.year if today.month > 5 else today.year - 1)  # the last full season
for league in out.values():
    league["teams"].sort(key=lambda t: t[1])
path = Path(__file__).parent.parent / "web" / "teams.json"
path.write_text(json.dumps(out, separators=(",", ":"), ensure_ascii=False))
print({k: (len(v["confs"]), len(v["teams"])) for k, v in out.items()}, path.stat().st_size, "bytes; longest name",
      max(len(t[1].encode()) for v in out.values() for t in v["teams"] + v["confs"]))
