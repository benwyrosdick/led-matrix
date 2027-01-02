"""Regenerates src/logos.bin, the small team logos shown before a game.

Run this after make_teams.py. Needs Pillow: python3 tools/make_logos.py

Each logo is 26x18 pixels with 16 colors: the team id (4 bytes, plus
PROS below for pro teams), the colors as
RGB565 (32 bytes, the first is black), then two pixels per byte (234 bytes).
All numbers are little-endian, and the logos are sorted by team id.

College baseball has its own team ids, so the file starts with a list of them:
how many there are (4 bytes), then for each its id plus COLLEGE_BASEBALL and the
id of the school's logo (4 bytes each).
"""
import io
import json
import re
import struct
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from urllib.error import HTTPError
from urllib.request import urlopen

from PIL import Image

WIDTH, HEIGHT = 26, 18  # must match LOGO_W and LOGO_H in src/face.h
PROS = {"nfl": 1000000, "nba": 2000000, "mlb": 3000000}  # added to the ids; must match LEAGUES in src/sports.h
COLLEGE_BASEBALL = 4000000  # as above
ROOT = Path(__file__).parent.parent


def download(path):
    for folder in ("500-dark", "500"):  # the first is drawn for dark backgrounds
        for tries_left in (2, 1, 0):
            try:
                return urlopen(f"https://a.espncdn.com/i/teamlogos/{path.replace('/', f'/{folder}/')}.png", timeout=15).read()
            except HTTPError as e:
                if e.code in (403, 404):
                    break
                if not tries_left:
                    raise
            except OSError:  # a dropped connection
                if not tries_left:
                    raise
    return None


def shrink(png):
    logo = Image.open(io.BytesIO(png)).convert("RGBA")
    logo = logo.crop(logo.getchannel("A").point(lambda a: 255 * (a > 40)).getbbox())
    scale = min(WIDTH / logo.width, HEIGHT / logo.height)
    size = max(1, round(logo.width * scale)), max(1, round(logo.height * scale))
    black = Image.new("RGBA", logo.size, (0, 0, 0, 255))
    small = Image.alpha_composite(black, logo).convert("RGB").resize(size, Image.Resampling.LANCZOS)
    out = Image.new("RGB", (WIDTH, HEIGHT))
    out.paste(small, ((WIDTH - size[0]) // 2, (HEIGHT - size[1]) // 2))
    return out


def encode(team, image):
    few = image.quantize(15, Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    flat = few.getpalette()[:45]
    colors = [(0, 0, 0)] + [tuple(flat[i:i + 3]) for i in range(0, len(flat), 3)]
    colors += [(0, 0, 0)] * (16 - len(colors))
    pixels = [0 if max(rgb) < 24 else i + 1 for i, rgb in zip(few.tobytes(), image.convert("RGB").getdata())]
    return (struct.pack("<I16H", team, *((r >> 3) << 11 | (g >> 2) << 5 | b >> 3 for r, g, b in colors))
            + bytes(a << 4 | b for a, b in zip(pixels[::2], pixels[1::2])))


def baseball_schools():
    """College baseball team id -> the school's id, which is in the address of its logo."""
    url = "https://site.api.espn.com/apis/site/v2/sports/baseball/college-baseball/teams?limit=1000"
    schools = {}
    for entry in json.load(urlopen(url, timeout=60))["sports"][0]["leagues"][0]["teams"]:
        found = re.search(r"/ncaa/500(?:-dark)?/(\d+)\.", " ".join(logo["href"] for logo in entry["team"].get("logos", [])))
        if found:
            schools[int(entry["team"]["id"])] = int(found[1])
    return schools


if __name__ == "__main__":
    names, paths, schools = {}, {}, baseball_schools()
    pairs = []
    for key, league in json.loads((ROOT / "web" / "teams.json").read_text()).items():
        for id, name, abbr, _ in league["teams"]:
            if key == "cbase":
                if id not in schools:
                    print("No school found for", name)
                    continue
                pairs.append((COLLEGE_BASEBALL + id, schools[id]))
                id = schools[id]
            team = PROS.get(key, 0) + id
            names.setdefault(team, name)
            paths[team] = f"{key}/{abbr.lower()}" if key in PROS else f"ncaa/{id}"
    teams = sorted(names)
    with ThreadPoolExecutor(12) as pool:
        pngs = list(pool.map(download, [paths[t] for t in teams]))
    out = struct.pack("<I", len(pairs)) + b"".join(struct.pack("<II", *pair) for pair in sorted(pairs))
    start = len(out)
    out += b"".join(encode(team, shrink(png)) for team, png in zip(teams, pngs) if png)
    (ROOT / "src" / "logos.bin").write_bytes(out)
    print((len(out) - start) // 270, "logos,", len(out), "bytes; no logo for:", [names[t] for t, p in zip(teams, pngs) if not p])
