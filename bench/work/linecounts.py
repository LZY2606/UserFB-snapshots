#!/usr/bin/env python3 -I
# Pull per-line execution counts for the math hot loops from coverage JSON.
import json, sys
path, lo, hi = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
d = json.load(open(path))
segs = d["data"][0]["files"][0]["segments"]
# segments: [line, col, count, isRegionEntry, hasCount, isGap]
line_count = {}
for ln, col, cnt, isreg, hasCount, isGap in segs:
    if hasCount and not isGap:
        line_count[ln] = max(line_count.get(ln, 0), cnt)
for ln in range(lo, hi+1):
    if ln in line_count:
        print(ln, line_count[ln])
