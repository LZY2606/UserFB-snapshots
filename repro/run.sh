#!/bin/sh
# Nightly dictionary rebuild, reduced: import a 100k-entry export into a fresh
# trie, then retire half of the entries. Prints how long each step takes.
set -e
here=$(cd "$(dirname "$0")" && pwd)
sh "$here/build.sh" >/dev/null
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
printf '[0x0061,0x007a]\n[0x0e01,0x0e5b]\n' > "$work/dict.abm"
python3 "$here/make_words.py" 100000 7 "$work/export.txt"
awk 'NR % 2 == 0 { print $1 }' "$work/export.txt" > "$work/retire.txt"
cd "$work"
echo "== import 100000 entries"
/usr/bin/time -p "$here/out/trietool" dict add-list -e utf-8 export.txt
echo "== retire 50000 entries"
/usr/bin/time -p "$here/out/trietool" dict delete-list -e utf-8 retire.txt
echo "== remaining entries: $("$here/out/trietool" dict list | wc -l | tr -d ' ')"
ls -l dict.tri | awk '{print "== dict.tri bytes: " $5}'
