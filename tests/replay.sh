#!/usr/bin/env bash
# Replay the sample streams in tests/samples through the CLI and the library.
# Usage: tests/replay.sh [file ...]
set -u
cd "$(dirname "$0")/.."
make -s >/dev/null || exit 1
cc -std=c99 -Os -Isrc tests/decode_probe.c build/bin/liblzfse.a -o build/bin/decode_probe || exit 1
files=("$@"); [ ${#files[@]} -eq 0 ] && files=(tests/samples/*.lzfse)
for f in "${files[@]}"; do
  start=$(python3 -c 'import time;print(time.time())')
  perl -e 'alarm shift; exec @ARGV' 20 ./build/bin/lzfse -decode -i "$f" -o /dev/null 2>"${TMPDIR:-/tmp}/lzfse_replay.err"
  rc=$?
  end=$(python3 -c 'import time;print(time.time())')
  printf '%-40s exit=%-3s %6.2fs  %s\n' "$f" "$rc" "$(python3 -c "print($end-$start)")" "$(tail -c 80 "${TMPDIR:-/tmp}/lzfse_replay.err" | tr '\n' ' ')"
done
./build/bin/decode_probe "${files[@]}"
