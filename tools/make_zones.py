#!/usr/bin/env python3
"""Makes src/zones.h: every city in the time zone database with its rule.
Run it again when a country changes its clocks:
    pip install --upgrade tzdata && python3 tools/make_zones.py"""
import os, struct, time, tzdata

base = os.path.join(os.path.dirname(tzdata.__file__), "zoneinfo")
UNTIL = 2524608000      # 2050


def rule(name):
    """The rule, with the known exceptions to it in front: @T/S means 'before time T it is S seconds from UTC'."""
    data = open(f"{base}/{name}", "rb").read()
    head = data.index(b"TZif", 4)                               # the second part has 64-bit times
    _, _, _, count, types, _ = struct.unpack(">6l", data[head + 20:head + 44])
    at = head + 44
    times = struct.unpack(f">{count}q", data[at:at + 8 * count])
    kinds = data[at + 8 * count:at + 9 * count]
    offsets = [struct.unpack(">l", data[at + 9 * count + 6 * i:][:4])[0] for i in range(types)]
    before = [offsets[0]] + [offsets[k] for k in kinds]
    exceptions = "".join(f"@{t}/{before[i]}" for i, t in enumerate(times) if time.time() < t < UNTIL)
    return exceptions + data.split(b"\n")[-2].decode()


names = sorted({l.split("\t")[2].strip() for l in open(base + "/zone.tab") if not l.startswith("#")} | {"UTC"})
with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../src/zones.h"), "w") as f:
    f.write(f"// Made by tools/make_zones.py from the time zone database {tzdata.IANA_VERSION} (public domain).\n"
            "static const struct { const char *name, *rule; } ZONES[] = {\n")
    f.writelines(f'    {{"{n}", "{rule(n)}"}},\n' for n in names)
    f.write("};\n#define NZONES ((int)(sizeof ZONES / sizeof ZONES[0]))\n")
print(len(names), "zones, tzdata", tzdata.IANA_VERSION, "exceptions:", [n for n in names if "@" in rule(n)])
