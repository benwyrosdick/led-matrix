"""Regenerates web/teams.json, the teams and conferences the settings page can search.

Run this each season, since teams change conference: python3 tools/make_teams.py
"""
import json
from concurrent.futures import ThreadPoolExecutor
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
}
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
for league in out.values():
    league["teams"].sort(key=lambda t: t[1])
path = Path(__file__).parent.parent / "web" / "teams.json"
path.write_text(json.dumps(out, separators=(",", ":"), ensure_ascii=False))
print({k: (len(v["confs"]), len(v["teams"])) for k, v in out.items()}, path.stat().st_size, "bytes; longest name",
      max(len(t[1].encode()) for v in out.values() for t in v["teams"] + v["confs"]))
