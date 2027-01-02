"""Records the scenes, sounds and case models for the website in site/.

    python3 tools/make_site.py [folder with the case's STL files]

Uses the simulator, so the site shows what the clock really draws. The games
are made up. Needs what the simulator needs, and ffmpeg.
"""
import base64
import json
import re
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent / "simulator"))
import serve  # noqa: E402

SITE = serve.ROOT / "site"
FPS = 20


def png(frames):
    """Frames of RGB565 pixels, one above the other."""
    rows = b""
    for frame in frames:
        values = struct.unpack("<2048H", frame)
        for y in range(32):
            rows += b"\0" + bytes(v for c in values[y * 64:y * 64 + 64] for v in ((c >> 11) * 255 // 31, (c >> 5 & 63) * 255 // 63, (c & 31) * 255 // 31))
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 64, 32 * len(frames), 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def font():
    """The columns of each letter the site draws itself, for the visitor's own time."""
    source = next((serve.ROOT / ".pio" / "libdeps" / "clock").glob("**/glcdfont.c")).read_text()
    numbers = [int(n, 16) for n in re.findall(r"0x[0-9A-Fa-f]{2}", source.split("font[]", 1)[1])]
    return {c: numbers[ord(c) * 5:ord(c) * 5 + 5] for c in sorted(set("0123456789APM" "SunMonTueWedThuFriSat"))}


def georgia(score): return serve.team(61, "UGA", "ba0c2f", score, record="9-3")
def auburn(score): return serve.team(2, "AUB", "002b5c", score, record="10-2")


def main():
    scenes = {}
    with tempfile.TemporaryDirectory() as work:
        serve.WORK = Path(work)
        serve.build()
        sim = serve.sim = serve.Simulator()
        sim.settings({"sports": True, "sportsClock": False, "gameSeconds": 60, "sounds": True, "follows": []})
        sim.change({"time": "2027-01-02T17:10"})
        sim.weather = "partly"
        sim.load_weather()

        def record(name, seconds=0):
            frames, started = [], time.time()
            while not frames or time.time() - started < seconds:
                frames.append(sim.frame())
                time.sleep(max(0, started + len(frames) / FPS - time.time()))
            scenes[name] = {"frames": len(frames), "png": "data:image/png;base64," + base64.b64encode(png(frames)).decode()}

        def wait(seconds):  # the wheel is read with each frame
            end = time.time() + seconds
            while time.time() < end:
                sim.frame()
                time.sleep(0.02)

        def turn(keys, seconds=0.1):
            for down, lasts in ((keys, seconds), (0, 0.05)):
                sim.run(f"wheel {sim.now()} {down}")
                wait(lasts)

        live = {"possession": "2", "down": 3, "distance": 6, "yardLine": 44, "shortDownDistanceText": "3rd & 6"}
        serve.EXAMPLES.update({
            "upcoming": serve.example("", "cfb", "pre", "SCHEDULED", 0, "0:00", georgia(0), auburn(0), network="ESPN"),
            "football": serve.example("", "cfb", "in", "IN_PROGRESS", 3, "6:41", georgia(17), auburn(20), live),
            "basketball": serve.example("", "mbb", "in", "IN_PROGRESS", 2, "8:15", georgia(66), auburn(67), network="ESPN"),
            "final": serve.example("", "cfb", "post", "FINAL", 4, "0:00", georgia(24), auburn(31)),
        })
        serve.FOULS["basketball"] = (8, 5)
        serve.IDS.update({name: 100 + i for i, name in enumerate(serve.EXAMPLES)})
        for name in ("upcoming", "football", "basketball", "final"):
            sim.games = name
            sim.load_games()
            record(name)

        sim.games = "football"
        sim.load_games()
        turn(1)
        record("brightness")
        wait(1.6)
        turn(2)
        wait(0.4)
        record("press")
        wait(1.6)
        turn(2)
        wait(2)
        turn(2, 0.8)
        record("menu")
        turn(2, 0.8)

        # Scores are found by comparing two updates
        def scores(name, league, before, after, seconds):
            sim.games = name
            serve.IDS[name] = 200 + len(scenes)
            for points in (before, after):
                event = serve.example("", league, "in", "IN_PROGRESS", 3, "6:41", georgia(17), auburn(points), live)
                sim.run(f"scores {sim.now()} 1 " + " ".join(sim.write_examples(sim.now(), {name: event})))
            record(name, seconds)

        scores("touchdown", "cfb", 14, 20, 4.9)
        scores("fieldgoal", "cfb", 17, 20, 4.1)
        # Baskets come from the plays instead
        game = serve.IDS["threepointer"] = 300
        event = serve.example("", "mbb", "in", "IN_PROGRESS", 2, "8:15", georgia(66), auburn(67))
        sim.run(f"scores {sim.now()} 1 " + " ".join(sim.write_examples(sim.now(), {"threepointer": event})))
        shot = {"period": {"number": 2}, "scoringPlay": True, "awayScore": 66, "team": {"id": "2"}}
        plays = [{**shot, "scoreValue": 2, "homeScore": 64}, {**shot, "scoreValue": 3, "homeScore": 67}]
        path = serve.WORK / "plays.json"
        for count in (1, 2):
            path.write_text(json.dumps({"plays": plays[:count]}, separators=(",", ":")))
            sim.run(f"fouls {game} {path}")
        sim.frame()
        record("threepointer", 2.2)

        sim.settings({"sports": False})
        base = sim.now() // 20 * 20
        weather = []
        for page in range(4):
            weather.append(sim.run(f"frame {base + page * 5}")[1])
        scenes["clock"] = {"frames": 4, "png": "data:image/png;base64," + base64.b64encode(png(weather)).decode()}

        for name, kind in (("touchdown", 0), ("fieldgoal", 3), ("threepointer", 6)):
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", "-", "-b:a", "64k", str(SITE / "sounds" / f"{name}.mp3")],
                           input=sim.sound_file(kind), check=True)
        sim.process.kill()
    (SITE / "scenes.js").write_text("// Made by tools/make_site.py\nexport const FPS = %d;\nexport const font = %s;\nexport const scenes = %s;\n"
                                    % (FPS, json.dumps(font()), json.dumps(scenes)))

    if len(sys.argv) > 1:  # text STL files to the much smaller binary kind
        for part in ("body", "back"):
            numbers = re.findall(r"vertex\s+(\S+)\s+(\S+)\s+(\S+)", (Path(sys.argv[1]) / f"led-matrix-case-{part}.stl").read_text())
            data = b"".join(struct.pack("<12fH", 0, 0, 0, *(float(v) for p in numbers[i:i + 3] for v in p), 0) for i in range(0, len(numbers), 3))
            (SITE / "case" / f"led-matrix-case-{part}.stl").write_bytes(bytes(80) + struct.pack("<I", len(numbers) // 3) + data)


main()
