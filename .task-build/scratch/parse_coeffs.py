#!/usr/bin/env python3 -I
import re, sys

def parse(path):
    lines = open(path).read().splitlines()
    mbs = []
    cur = None
    for ln in lines:
        m = re.search(r"DCT coeffs of MB at (\d+)x(\d+):", ln)
        if m:
            if cur: mbs.append(cur)
            cur = {"mb": (int(m.group(1)), int(m.group(2))), "blocks": []}
            continue
        # coefficient lines start with optional log prefix then numbers; detect a line with >=64 ints
        nums = re.findall(r"-?\d+", ln.split("]", 1)[-1] if "]" in ln and "DCT" not in ln else ln)
        # ffmpeg log lines have prefix like [mpeg2video @ 0x..]  then numbers
        if cur is not None:
            # grab everything after the last ']'
            payload = ln[ln.rfind("]")+1:] if "]" in ln else ln
            vals = payload.split()
            if len(vals) == 64 and all(re.fullmatch(r"-?\d+", v) for v in vals):
                cur["blocks"].append([int(v) for v in vals])
    if cur: mbs.append(cur)
    return mbs

for path in sys.argv[1:]:
    mbs = parse(path)
    print(f"##### {path.split('/')[-1]}: {len(mbs)} MB dumps")
    for mi, mb in enumerate(mbs):
        if len(mb["blocks"]) != 6:
            print(f" MB{mi} at {mb['mb']}: only {len(mb['blocks'])} blocks"); continue
        nz_summary = []
        for b, blk in enumerate(mb["blocks"]):
            nz = [(i, v) for i, v in enumerate(blk) if v != 0]
            nz_summary.append(f"b{b}:{nz}")
        print(f" MB{mi} pos{mb['mb']} " + " | ".join(nz_summary))
