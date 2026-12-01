import subprocess, os, tempfile, sys
d = tempfile.mkdtemp()
r = subprocess.run([".task-build/example", d], capture_output=True, text=True)
print("exit", r.returncode, r.stdout, r.stderr)
for f in ("before.ppm", "after.ppm", "work.csv"):
    p = os.path.join(d, f)
    print(f, os.path.exists(p), os.path.getsize(p) if os.path.exists(p) else 0)
print(open(os.path.join(d, "work.csv")).read())
