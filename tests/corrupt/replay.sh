#!/bin/sh
# Replay the .fpz files under samples/ through the fpzip command-line decoder.
# For each file prints exit status (or signal), stderr tail, CPU seconds and peak RSS.
#   sh tests/corrupt/replay.sh            # uses bin/fpzip (run `make` first)
#   SAN=1 sh tests/corrupt/replay.sh      # builds an ASan/UBSan copy under build-san/ and uses it
#   FPZIP=/path/to/fpzip sh tests/corrupt/replay.sh
# Each decode is limited to CPU_LIMIT seconds of CPU (default 5).
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
dir="$root/tests/corrupt/samples"
cpu=${CPU_LIMIT:-5}
if [ "${SAN:-0}" = 1 ]; then
  rm -rf "$root/build-san" && mkdir -p "$root/build-san"
  (cd "$root" && tar cf - Config Makefile include src utils tests/Makefile tests/testfpzip.c) | (cd "$root/build-san" && tar xf -)
  (cd "$root/build-san" && make FLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -I../include" >/dev/null 2>&1) || { echo "sanitizer build failed"; exit 2; }
  exe="$root/build-san/bin/fpzip"
  export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
else
  exe=${FPZIP:-$root/bin/fpzip}
fi
[ -x "$exe" ] || { echo "missing $exe (run make)"; exit 2; }
case $(uname) in Darwin) tflag=-l ;; *) tflag=-v ;; esac
out=$(mktemp -d)
for f in "$dir"/*.fpz; do
  n=$(basename "$f")
  ( ulimit -t "$cpu"; /usr/bin/time $tflag "$exe" -d -q -i "$f" -o "$out/o.raw" ) >"$out/log" 2>&1
  rc=$?
  rss=$(awk '/maximum resident set size/ {print $1} /Maximum resident set size/ {print $NF*1024}' "$out/log" | head -1)
  cpus=$(awk '/ user / {print $3+$5} /User time/ {u=$NF} /System time/ {print u+$NF}' "$out/log" | head -1)
  msg=$(grep -v -e 'resident' -e 'real' -e 'time' -e '^ *[0-9]' "$out/log" | grep -E 'fpzip|cannot|failed|ERROR|runtime error|terminat|SUMMARY' | head -2 | tr '\n' ' ')
  printf '%-26s rc=%-4s cpu=%-6s peak_rss=%sMiB  %s\n' "$n" "$rc" "${cpus:-?}" "$(( ${rss:-0} / 1048576 ))" "$msg"
  rm -f "$out/o.raw"
done
rm -rf "$out"
