#!/usr/bin/env python3
"""Compares difftest output of the original and the modified library.

Rules enforced:
  - `enc` lines are byte-identical (encoding must not change)
  - original `ok`    -> modified `ok` with the same size and content hash
  - original `PANIC` -> modified `err` (corrupt input becomes an error, never a crash)
  - original `err`   -> modified `err`
  - `state` lines identical, no extra lines in the modified output
"""
import re
import sys


def parse(path):
    recs = {}
    for line in open(path):
        line = line.strip()
        m = re.match(r"^(enc|dec|cut|flip|short|trail) (a\d) (c\d+) (.*)$", line)
        if m:
            recs[(m.group(1), m.group(2), m.group(3))] = m.group(4)
        elif line.startswith("state a"):
            parts = line.split()
            recs[("state", parts[1], "")] = " ".join(parts[2:])
        elif line.startswith("capi "):
            parts = line.split()
            recs[("capi", " ".join(parts[1:3]), "")] = " ".join(parts[3:])
    return recs


orig = parse(sys.argv[1])
new = parse(sys.argv[2])

fails = []
checked = 0
for k, v in orig.items():
    if k[0] == "enc":
        checked += 1
        if new.get(k) != v:
            fails.append(f"ENC MISMATCH {k}: orig={v} new={new.get(k)}")
    elif k[0] in ("dec", "cut", "flip", "short", "trail"):
        checked += 1
        nv = new.get(k)
        if v.startswith("ok"):
            if nv != v:
                fails.append(f"OK CHANGED {k}: orig={v} new={nv}")
        elif v == "PANIC":
            if nv != "err":
                fails.append(f"PANIC NOT CONVERTED {k}: new={nv}")
        elif v == "err" and nv != "err":
            fails.append(f"ERR CHANGED {k}: new={nv}")
    elif k[0] == "state":
        checked += 1
        if new.get(k) != v:
            fails.append(f"STATE {k}: orig={v} new={new.get(k)}")

for k in new:
    if k[0] != "capi" and k not in orig:
        fails.append(f"EXTRA LINE IN NEW {k}: {new[k]}")

print(f"checked {checked} comparable cases ({len(orig)} orig lines, {len(new)} new lines)")
for k, v in sorted(new.items()):
    if k[0] == "capi":
        print(f"new capi: {' '.join(k[1:])} -> {v}")
if fails:
    print(f"FAILURES: {len(fails)}")
    for f in fails[:40]:
        print(" ", f)
    sys.exit(1)
print("ALL RULES SATISFIED")
