"""Regenerates web/timezones.json: POSIX rule -> the zone names that use it.

The clock needs POSIX rules (CST6CDT,...), but place searches return zone names
(America/Chicago). Run: python3 tools/make_timezones.py
"""
import json
from collections import defaultdict
from pathlib import Path
from zoneinfo import available_timezones

rules = defaultdict(list)
for name in sorted(available_timezones()):
    data = Path("/usr/share/zoneinfo", name)
    if "/" not in name or name.startswith("Etc/") or not data.exists():
        continue
    rule = data.read_bytes().rstrip(b"\n").rsplit(b"\n", 1)[-1].decode()
    rules[rule].append(name)
out = Path(__file__).parent.parent / "web" / "timezones.json"
out.write_text(json.dumps({r: " ".join(z) for r, z in rules.items()}, separators=(",", ":")))
print(len(rules), "rules,", out.stat().st_size, "bytes")
