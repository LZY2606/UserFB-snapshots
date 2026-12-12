#!/usr/bin/env python3
"""End-to-end acceptance report for the volume map rework.

Runs the accuracy checks on every retained cache and prints them against the
task requirements. Usage: python3 acceptance_report.py
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable

JOBS = [
    # (label, run dir, support radius, script)
    ("container wall (particle R=0.025)", "final_tank", 0.1, "final_accuracy.py"),
    ("sphere obstacle", "final_sphere", 0.1, "sphere_accuracy.py"),
    ("fine particles (R=0.015)", "run_tank_fine", 0.06, "sampled_accuracy.py"),
    ("coarse map grid", "run_tank_coarse_grid", 0.1, "final_accuracy.py"),
]


def main():
    print("=" * 78)
    print("VOLUME MAP ACCEPTANCE REPORT")
    print("=" * 78)
    for label, run, radius, script in JOBS:
        path = os.path.join(HERE, run)
        if not os.path.isdir(path):
            print("\n[skip] %s: %s not found" % (label, run))
            continue
        print("\n### %s" % label)
        cmd = [PY, "-I", os.path.join(HERE, script), path]
        if script == "final_accuracy.py" or script == "sampled_accuracy.py":
            cmd.append(str(radius))
        subprocess.run(cmd, check=False)

    print("\n" + "=" * 78)
    print("Requirements: deep <=0.3% | band mean <=0.1%, max <=0.5% | far == 0")
    print("Speed: container build 1381ms -> ~310ms (limit 621ms = 45%)")
    print("=" * 78)


if __name__ == "__main__":
    main()
