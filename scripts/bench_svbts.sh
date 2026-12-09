#!/bin/sh
# Pack a synthetic gateway flush log and scan it, reporting the cost of the
# scan as reported by the OS (instructions retired / cycles).
set -e
cd "$(dirname "$0")/.."
make -s svbts
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 scripts/gen_flushlog.py "$work/flush.log" "${1:-1000000}"
./svbts pack "$work/flush.log" "$work/gw.svts"
ls -l "$work/gw.svts" | awk '{print "archive bytes:", $5}'
case "$(uname -s)" in
  Darwin) /usr/bin/time -l ./svbts scan "$work/gw.svts" 2>"$work/time.txt"
          grep -E "instructions retired|cycles elapsed" "$work/time.txt" ;;
  *)      if command -v perf >/dev/null 2>&1; then
            perf stat -e instructions,cycles ./svbts scan "$work/gw.svts"
          else
            time ./svbts scan "$work/gw.svts"
          fi ;;
esac
