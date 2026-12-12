#!/usr/bin/env python3
import os, subprocess, sys, resource, statistics, time

def run_once(binpath, args, cwd):
    t0 = time.monotonic()
    p = subprocess.Popen([binpath] + args, cwd=cwd,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    _, status, ru = os.wait4(p.pid, 0)
    wall = time.monotonic() - t0
    cpu = ru.ru_utime + ru.ru_stime
    rc = os.waitstatus_to_exitcode(status)
    return cpu, wall, rc

def main():
    binpath = sys.argv[1]
    reps = int(sys.argv[2]) if len(sys.argv) > 2 else 5
    cwd = sys.argv[-1]
    args = sys.argv[3:-1] if len(sys.argv) > 4 else ["1e5", "15000"]
    cpus, walls = [], []
    for i in range(reps):
        cpu, wall, rc = run_once(binpath, args, cwd)
        cpus.append(cpu); walls.append(wall)
        print(f"  rep{i}: cpu={cpu:.3f}s wall={wall:.3f}s rc={rc}", flush=True)
    print(f"{os.path.basename(binpath)}: cpu min={min(cpus):.3f} med={statistics.median(cpus):.3f} "
          f"max={max(cpus):.3f} | wall med={statistics.median(walls):.3f}")

if __name__ == "__main__":
    main()
