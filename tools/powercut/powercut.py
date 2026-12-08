#!/usr/bin/env python3
"""Power-cut soak for the BitCask engine.

Builds the restart_soak example and the powercut shim, then:

  soak   runs the restart workload once and reports bytes written to disk per
         byte of user data (write amplification).
  crash  replays the workload, cutting power right before selected file-system
         events, rebuilds what the disk could contain afterwards, reopens it
         like a restarted node and counts acknowledged writes that were lost
         and deleted keys that came back.

Disk models after a cut:
  process   the process died, the kernel kept everything it was given;
  data      directory changes and file truncations reached the disk in
            order, file contents only up to their last sync;
  strict    like data, but directory entries only as of the last sync of
            the directory.

Usage: python3 tools/powercut/powercut.py [soak|crash|all] [--profile P] [--points N]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_PROFILE = ("hotcold:base=900,cycles=14,cold=70,hot=260,hk=7,del=0.04,"
                   "vlen=112,hlen=20,flush=30,frac=0.10,minb=2048,seed=11")


def build(work):
    lib = os.path.join(work, "powercut.so" if sys.platform != "darwin" else "powercut.dylib")
    src = os.path.join(ROOT, "tools", "powercut", "powercut.c")
    flags = ["-dynamiclib"] if sys.platform == "darwin" else ["-shared", "-fPIC", "-ldl"]
    subprocess.run(["cc", "-O2", "-o", lib, src] + flags, check=True)
    target = os.environ.get("CARGO_TARGET_DIR", os.path.join(ROOT, "target"))
    subprocess.run(["cargo", "build", "--quiet", "--example", "restart_soak"], cwd=ROOT, check=True)
    return lib, os.path.join(target, "debug", "examples", "restart_soak")


def shim_env(lib, **extra):
    env = dict(os.environ)
    env["DYLD_INSERT_LIBRARIES" if sys.platform == "darwin" else "LD_PRELOAD"] = lib
    env.update({k: str(v) for k, v in extra.items()})
    return env


def run_workload(binary, lib, profile, work, crash_at=None):
    db = tempfile.mkdtemp(dir=work, prefix="db")
    shadow = tempfile.mkdtemp(dir=work, prefix="shadow")
    events = os.path.join(shadow, "..events")
    stats = os.path.join(shadow, "..stats")
    extra = {"PC_SHADOW": shadow, "PC_EVENTS": events, "PC_STATS": stats}
    if crash_at is not None:
        extra["PC_CRASH_AT"] = crash_at
    p = subprocess.run([binary, "run", os.path.join(db, "bitcask"), profile],
                       env=shim_env(lib, **extra), capture_output=True, text=True)
    acked = 0
    summary = None
    for line in p.stdout.splitlines():
        if line.startswith("ack "):
            acked = int(line.split()[1])
        elif line.startswith("done "):
            summary = dict(kv.split("=") for kv in line.split()[1:])
    ev = []
    if os.path.exists(events):
        with open(events) as f:
            ev = [line.split()[1] for line in f if line.strip()]
    st = {}
    if os.path.exists(stats):
        with open(stats) as f:
            st = dict(line.split() for line in f if line.strip())
    return {"db": db, "shadow": shadow, "rc": p.returncode, "acked": acked, "summary": summary,
            "events": ev, "stats": st, "stderr": p.stderr[-2000:]}


def durable(shadow, ino):
    data = b""
    path = os.path.join(shadow, "ino_%d" % ino)
    if os.path.exists(path):
        with open(path, "rb") as f:
            data = f.read()
    cut = os.path.join(shadow, "len_%d" % ino)
    if os.path.exists(cut):
        with open(cut) as f:
            data = data[:int(f.read().strip())]
    return data


def reconstruct(res, model, out):
    os.makedirs(out)
    db, shadow = res["db"], res["shadow"]
    if model == "process":
        for name in os.listdir(db):
            shutil.copyfile(os.path.join(db, name), os.path.join(out, name))
        return
    if model == "data":
        entries = [(name, os.stat(os.path.join(db, name)).st_ino) for name in os.listdir(db)]
    else:
        entries = []
        dmap = os.path.join(shadow, "dir_%d" % os.stat(db).st_ino)
        if os.path.exists(dmap):
            with open(dmap) as f:
                for line in f:
                    name, ino = line.rstrip("\n").split("\t")
                    entries.append((name, int(ino)))
    for name, ino in entries:
        with open(os.path.join(out, name), "wb") as f:
            f.write(durable(shadow, ino))


def check(binary, profile, path, acked):
    p = subprocess.run([binary, "check", path, profile, str(acked)], capture_output=True, text=True)
    if p.returncode != 0:
        return {"error": (p.stderr.strip().splitlines() or ["exit %d" % p.returncode])[-1]}
    line = [l for l in p.stdout.splitlines() if l.startswith("check ")][-1]
    return {k: int(v) for k, v in (kv.split("=") for kv in line.split()[1:])}


def pick_points(events, limit):
    n = len(events)
    pts = set()
    for i, kind in enumerate(events, 1):
        if kind != "sync":
            pts.update({i, i + 1, i + 2})
    stride = max(1, n // max(1, limit // 3))
    pts.update(range(stride, n + 1, stride))
    pts = sorted(p for p in pts if 1 <= p <= n)
    if len(pts) > limit:
        step = len(pts) / limit
        pts = sorted({pts[int(i * step)] for i in range(limit)})
    return pts


def soak(binary, lib, profile, work):
    res = run_workload(binary, lib, profile, work)
    if res["rc"] != 0 or not res["summary"]:
        print("workload failed:", res["stderr"])
        return None
    user = int(res["summary"]["user_bytes"])
    written = int(res["stats"].get("write_bytes", 0))
    amp = written / user
    print("soak: %s restarts, %d user bytes, %d bytes written -> write amplification %.2f, "
          "restarts that left garbage above threshold: %s"
          % (res["summary"]["restarts"], user, written, amp, res["summary"]["reclaim_misses"]))
    return {"amp": amp, "reclaim_misses": int(res["summary"]["reclaim_misses"]), "events": res["events"]}


def crash(binary, lib, profile, work, limit, events=None):
    if events is None:
        events = run_workload(binary, lib, profile, work)["events"]
    totals = {m: {"lost": 0, "resurrected": 0, "unknown": 0, "errors": 0, "bad_points": 0}
              for m in ("process", "data", "strict")}
    points = pick_points(events, limit)
    for at in points:
        res = run_workload(binary, lib, profile, work, crash_at=at)
        if res["rc"] != 77:
            continue
        for model in totals:
            out = tempfile.mkdtemp(dir=work, prefix="after")
            os.rmdir(out)
            reconstruct(res, model, out)
            r = check(binary, profile, os.path.join(out, "bitcask"), res["acked"])
            t = totals[model]
            if "error" in r:
                t["errors"] += 1
                t["bad_points"] += 1
                print("  cut before event %d (%s), %s disk: reopen failed: %s"
                      % (at, events[at - 1], model, r["error"]))
                continue
            for k in ("lost", "resurrected", "unknown"):
                t[k] += r[k]
            if r["lost"] or r["resurrected"] or r["unknown"]:
                t["bad_points"] += 1
                print("  cut before event %d (%s), %s disk: acked=%d lost=%d resurrected=%d unknown=%d"
                      % (at, events[at - 1], model, res["acked"], r["lost"], r["resurrected"], r["unknown"]))
            shutil.rmtree(out, ignore_errors=True)
        shutil.rmtree(res["db"], ignore_errors=True)
        shutil.rmtree(res["shadow"], ignore_errors=True)
    print("crash: %d cut points" % len(points))
    for model, t in totals.items():
        print("  %-8s bad points %d, lost keys %d, resurrected %d, unexpected %d, reopen errors %d"
              % (model, t["bad_points"], t["lost"], t["resurrected"], t["unknown"], t["errors"]))
    return totals


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", nargs="?", default="all", choices=["soak", "crash", "all"])
    ap.add_argument("--profile", default=DEFAULT_PROFILE)
    ap.add_argument("--points", type=int, default=40)
    args = ap.parse_args()
    work = tempfile.mkdtemp(prefix="powercut")
    try:
        lib, binary = build(work)
        events = None
        if args.mode in ("soak", "all"):
            s = soak(binary, lib, args.profile, work)
            events = s and s["events"]
        if args.mode in ("crash", "all"):
            crash(binary, lib, args.profile, work, args.points, events)
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
