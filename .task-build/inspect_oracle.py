#!/usr/bin/env python3
import sys

D = "/Users/lzy/pro/UserFB/workspace/X3027/attempts/20261202T173057961906Z/repo/.task-build/dump"

def last_yuv(path, w, h):
    data = open(path, "rb").read()
    frame = w * h + (w // 2) * (h // 2) * 2
    assert len(data) % frame == 0, (path, len(data), frame)
    n = len(data) // frame
    y = data[(n - 1) * frame:(n - 1) * frame + w * h]
    return n, y

def stats(name, w, h, checks):
    n, y = last_yuv(f"{D}/{name}.yuv", w, h)
    def px(x, yy): return y[yy * w + x]
    print(f"== {name}: {n} frames decoded")
    for label, fn in checks:
        print(f"   {label}: {fn(px)}")

stats("01_idc0_oldest", 16, 16, [
    ("last frame Y unique-ish (corner/center)", lambda p: (p(0,0), p(8,8), p(15,15))),
    ("all Y == 16?", lambda p: all(p(x,y)==16 for y in range(16) for x in range(16))),
])
stats("02_two_slices", 32, 16, [
    ("MB0 center (8,8) expect 110", lambda p: p(8,8)),
    ("MB1 center (24,8) expect 200", lambda p: p(24,8)),
    ("MB0 all 110?", lambda p: all(p(x,y)==110 for y in range(16) for x in range(0,16))),
    ("MB1 all 200?", lambda p: all(p(x,y)==200 for y in range(16) for x in range(16,32))),
])
stats("03_cross_filter_on", 32, 16, [
    ("edge row0 x13..18", lambda p: [p(x,0) for x in range(13,19)]),
    ("edge row8 x13..18", lambda p: [p(x,8) for x in range(13,19)]),
    ("MB0 interior x0..13 all 100?", lambda p: all(p(x,y)==100 for y in range(16) for x in range(0,14))),
    ("MB1 interior x18..31 all 110?", lambda p: all(p(x,y)==110 for y in range(16) for x in range(18,32))),
])
stats("04_cross_filter_off", 32, 16, [
    ("edge row0 x14..17", lambda p: [p(x,0) for x in range(14,18)]),
    ("MB0 all 100?", lambda p: all(p(x,y)==100 for y in range(16) for x in range(0,16))),
    ("MB1 all 110?", lambda p: all(p(x,y)==110 for y in range(16) for x in range(16,32))),
])
stats("05_wrap_across", 16, 16, [
    ("all Y == 216 (fn13)?", lambda p: all(p(x,y)==216 for y in range(16) for x in range(16))),
    ("sample", lambda p: (p(0,0), p(8,8))),
])
stats("06_default", 16, 16, [
    ("all Y == 200 (newest fn2)?", lambda p: all(p(x,y)==200 for y in range(16) for x in range(16))),
])
stats("07_multi_op", 32, 16, [
    ("MB0 all 110 (ref0 -> op0 fn1)?", lambda p: all(p(x,y)==110 for y in range(16) for x in range(0,16))),
    ("MB1 all 16 (ref1 -> op1 fn0)?", lambda p: all(p(x,y)==16 for y in range(16) for x in range(16,32))),
    ("centers", lambda p: (p(8,8), p(24,8))),
])
stats("08_explicit_refidx", 32, 16, [
    ("MB0 all 16 (P-skip -> reordered[0]=fn0)?", lambda p: all(p(x,y)==16 for y in range(16) for x in range(0,16))),
    ("MB1 all 200 (ref_idx1 -> reordered[1]=fn2)?", lambda p: all(p(x,y)==200 for y in range(16) for x in range(16,32))),
    ("centers", lambda p: (p(8,8), p(24,8))),
])
