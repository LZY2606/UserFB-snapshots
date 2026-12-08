#!/usr/bin/env python3
"""Write a large, well-formed document of many small elements to stdout."""
import sys
n = int(sys.argv[1]) if len(sys.argv) > 1 else 200000
w = sys.stdout.write
w('<?xml version="1.0"?>\n<log>\n')
for i in range(n):
    w(f'  <entry id="{i}" level="info"\n         src="mod{i % 97}">message {i}</entry>\n')
w('</log>\n')
