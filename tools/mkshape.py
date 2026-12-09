#!/usr/bin/env python3
"""Emit adversarial-shape documents for memory testing."""
import sys
mode = sys.argv[1]
w = sys.stdout.write
if mode == "deep":
    n = int(sys.argv[2])
    for i in range(n):
        w(f"<lvl{i}>")
    w("x")
    for i in reversed(range(n)):
        w(f"</lvl{i}>")
elif mode == "attrs":
    n = int(sys.argv[2])
    w("<r " + " ".join(f'a{i}="v{i}"' for i in range(n)) + "/>")
elif mode == "longtext":
    n = int(sys.argv[2])
    w("<r>" + ("x" * n) + "</r>")
elif mode == "longcomment":
    n = int(sys.argv[2])
    w("<!--" + ("y" * n) + "--><r/>")
