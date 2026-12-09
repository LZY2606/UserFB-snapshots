#!/usr/bin/env bash
# Replays every file in fuzz/samples (or the files given) twice:
#   1. under ASan/UBSan: any sanitizer report, signal or hang is printed
#   2. with the plain build: result line plus the process heap high-water mark
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
B="$ROOT/build"
bash "$ROOT/fuzz/build.sh" "$B" >/dev/null || { echo "build failed"; exit 1; }
case "$(uname)" in Darwin) PRE=DYLD_INSERT_LIBRARIES; LIB="$B/libheappeak.dylib";; *) PRE=LD_PRELOAD; LIB="$B/libheappeak.so";; esac
TO=$(command -v timeout || command -v gtimeout || true)
files=("$@"); [ ${#files[@]} -gt 0 ] || files=("$ROOT"/fuzz/samples/*.laz)
for f in "${files[@]}"; do
  log=$(mktemp)
  ASAN_OPTIONS=detect_leaks=0:allocator_may_return_null=1:abort_on_error=0 UBSAN_OPTIONS=abort_on_error=0:print_stacktrace=1 ${TO:+$TO 20} "$B/lasread-san" "$f" >/dev/null 2>"$log"; rc=$?
  san=$(grep -E "runtime error|ERROR: AddressSanitizer" "$log" | head -1 | sed "s|$ROOT/||")
  hp=$(mktemp); rm -f "$hp"
  line=$(env $PRE="$LIB" HEAPPEAK_OUT="$hp" "$B/lasread" "$f" 2>/dev/null | sed "s|$ROOT/||")
  peak=$(awk '{print $2}' "$hp" 2>/dev/null); rm -f "$hp"
  printf '%s\n    heap-peak %s bytes; sanitizer rc=%s %s\n' "$line" "${peak:-?}" "$rc" "${san:+| $san}"
  rm -f "$log"
done
