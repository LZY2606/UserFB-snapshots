import subprocess, tempfile, os
d = tempfile.mkdtemp()
r = subprocess.run([".task-build/example", d], capture_output=True, text=True)
print("rc", r.returncode, "stderr", r.stderr[:300])

def parse(path):
    data = open(path, "rb").read()
    parts = data.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

w, h, p1 = parse(os.path.join(d, "before.ppm"))
_, _, p2 = parse(os.path.join(d, "after.ppm"))
diff = sum(1 for i in range(w * h) if p1[3 * i:3 * i + 3] != p2[3 * i:3 * i + 3])
nz = sum(1 for i in range(w * h) if any(p1[3 * i:3 * i + 3]))
print("diff pixels", diff, "nonblack", nz, "of", w * h)
