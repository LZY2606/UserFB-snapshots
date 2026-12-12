#!/usr/bin/env python3
import os, subprocess, sys, statistics, time

def run_once(binpath, args, cwd):
    p = subprocess.Popen([binpath] + args, cwd=cwd,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    return ru.ru_utime + ru.ru_stime

def main():
    # args: cwd reps label:path [label:path ...]
    cwd = sys.argv[1]; reps = int(sys.argv[2])
    cands = []
    for spec in sys.argv[3:]:
        label, path = spec.split("=", 1)
        cands.append((label, path))
    data = {lab: [] for lab, _ in cands}
    for r in range(reps):
        for lab, path in cands:
            cpu = run_once(path, ["1e5", "15000"], cwd)
            data[lab].append(cpu)
            print(f"round {r} {lab}: cpu={cpu:.3f}", flush=True)
    print("=== summary (CPU seconds) ===")
    for lab, _ in cands:
        v = sorted(data[lab])
        print(f"{lab:12s} min={v[0]:.3f} med={statistics.median(v):.3f} max={v[-1]:.3f}")

if __name__ == "__main__":
    main()
