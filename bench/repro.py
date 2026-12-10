import sys, os, random, subprocess, tempfile
sys.path.insert(0, os.path.join(os.path.dirname(__file__)))
import difftest as D

it = int(sys.argv[1])
rng = random.Random(it)
recs = D.make_records(rng)
mode = rng.choice(["unix", "crlf", "mix"])
raw = D.render(rng, recs, "unix" if mode == "mix" else mode)
if mode == "mix":
    raw = raw.replace(b"\r\n", b"\n")
    parts = raw.split(b"\n")
    raw = b"".join(p + (b"\r\n" if rng.random() < 0.5 else b"\n") for p in parts[:-1]) + parts[-1]
if rng.random() < 0.15 and raw:
    cut = rng.randrange(0, len(raw))
    raw = raw[:cut]
bed = D.make_bed(rng, recs)
args = []
if rng.random() < 0.35: args += ["-t"]
if rng.random() < 0.3: args += ["-s"]
if rng.random() < 0.4:
    lv = rng.choice([0, 1, 3, 10, 60, 1000]) if rng.random() < 0.3 else rng.randrange(0, 100)
    args += ["-l", str(lv)]
print("mode", mode, "args", args, "recs", recs)
print("RAW", repr(raw))
print("BED", repr(bed))
d = tempfile.mkdtemp()
open(os.path.join(d, "in.dat"), "wb").write(raw)
open(os.path.join(d, "reg.txt"), "wb").write(bed)
print("dir", d)
