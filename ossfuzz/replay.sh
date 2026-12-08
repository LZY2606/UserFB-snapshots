#!/usr/bin/env bash
# Replay a directory of archives through the read and checkcons fuzz targets
# built with AddressSanitizer/UBSan, and report per-file status and peak RSS.
#
#   ossfuzz/replay.sh [dir ...]        (default: ossfuzz/corpus)
#   BUILD_DIR=... to choose the build directory (default: build-replay)
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
build="${BUILD_DIR:-$root/build-replay}"
if [ ! -x "$build/ossfuzz/zip_checkcons_fuzzer" ] || [ ! -x "$build/ossfuzz/zip_read_fuzzer" ]; then
  cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Debug -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TOOLS=OFF -DBUILD_REGRESS=OFF -DBUILD_EXAMPLES=OFF -DBUILD_DOC=OFF -DBUILD_OSSFUZZ=ON \
    -DENABLE_COMMONCRYPTO=OFF -DENABLE_GNUTLS=OFF -DENABLE_OPENSSL=OFF \
    -DENABLE_BZIP2=OFF -DENABLE_LZMA=OFF -DENABLE_ZSTD=OFF \
    -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -O1" >/dev/null
fi
cmake --build "$build" -j4 --target zip_read_fuzzer zip_checkcons_fuzzer >/dev/null
[ $# -gt 0 ] || set -- "$root/ossfuzz/corpus"
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0:allocator_may_return_null=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}"
bad=0; total=0
printf '%-40s %-26s %-26s %s\n' file read checkcons peak_rss_kib
for d in "$@"; do
  for f in $(find "$d" -type f | sort); do
    total=$((total+1)); row=""; peak=0
    for t in zip_read_fuzzer zip_checkcons_fuzzer; do
      log="$(mktemp)"
      if /usr/bin/time -l "$build/ossfuzz/$t" "$f" >"$log" 2>&1; then rc=0; else rc=$?; fi
      st="ok"
      if grep -q "ERROR: AddressSanitizer" "$log"; then
        st="ASAN:$(grep -o 'ERROR: AddressSanitizer: [a-z-]*' "$log" | head -1 | awk '{print $3}')"
      elif grep -q "runtime error:" "$log"; then st="UBSAN"
      elif [ "$rc" -ne 0 ]; then st="exit=$rc"
      fi
      kb=$(( $(awk '/maximum resident set size/{print $1}' "$log") / 1024 ))
      [ "$kb" -gt "$peak" ] && peak=$kb
      [ "$st" = ok ] || bad=$((bad+1))
      row="$row $(printf '%-26s' "$st")"
      rm -f "$log"
    done
    printf '%-40s%s %s\n' "$(basename "$f")" "$row" "$peak"
  done
done
echo "files=$total failures=$bad"
