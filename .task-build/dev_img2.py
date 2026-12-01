import subprocess, tempfile, os
d = tempfile.mkdtemp()
subprocess.run([".task-build/example", d], capture_output=True, text=True)

def parse(path):
    data = open(path, "rb").read()
    parts = data.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

for name in ("before.ppm", "after.ppm"):
    w, h, p = parse(os.path.join(d, name))
    print(name, w, h)
    # classify colors: background backdrop is ~ (0.06,0.07,0.12)*255 -> dark blue
    cols = {}
    for i in range(w * h):
        c = tuple(p[3*i:3*i+3])
        cols[c] = cols.get(c, 0) + 1
    top = sorted(cols.items(), key=lambda kv: -kv[1])[:6]
    print(" top colors", top)

w, h, p1 = parse(os.path.join(d, "before.ppm"))
_, _, p2 = parse(os.path.join(d, "after.ppm"))
# bounding box of changed pixels
xs, ys = [], []
for y in range(h):
    for x in range(w):
        i = y*w+x
        if p1[3*i:3*i+3] != p2[3*i:3*i+3]:
            xs.append(x); ys.append(y)
print("changed bbox", (min(xs), max(xs), min(ys), max(ys)) if xs else None, "n", len(xs))
