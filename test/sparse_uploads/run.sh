#!/bin/sh
# Replays the sparse-matrix uploads in samples/ through matio, once under
# AddressSanitizer/UBSan and once with heap accounting.
#   sh test/sparse_uploads/run.sh [extra.mat ...]
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
b=${BUILD_DIR:-$root/build-sparse}
cfg="-DMATIO_MAT73=OFF -DMATIO_WITH_HDF5=OFF -DMATIO_SHARED=OFF -DMATIO_BUILD_TESTING=OFF"
jobs=${JOBS:-4}

cmake -S "$root" -B "$b/asan" $cfg -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" >/dev/null
cmake --build "$b/asan" --target matio -j "$jobs" >/dev/null
cmake -S "$root" -B "$b/plain" $cfg -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$b/plain" --target matio -j "$jobs" >/dev/null

cc -g -fsanitize=address,undefined -I"$root/src" -I"$b/asan/src" "$here/sparse_check.c" \
    "$b/asan/libmatio.a" -lz -o "$b/sparse_check_asan"
cc -O2 -dynamiclib "$here/heapstat.c" -o "$b/libheapstat.dylib" -install_name "$b/libheapstat.dylib"
cc -O2 -DWITH_HEAPSTAT -I"$root/src" -I"$b/plain/src" "$here/sparse_check.c" \
    "$b/plain/libmatio.a" -lz -L"$b" -lheapstat -o "$b/sparse_check"

if [ $# -gt 0 ]; then files="$*"; else files=$(ls "$here"/samples/*.mat); fi

echo "== heap usage"
"$b/sparse_check" $files

echo "== sanitizers"
for f in $files; do
    if ! ASAN_OPTIONS=detect_leaks=0 "$b/sparse_check_asan" "$f" >"$b/last.log" 2>&1; then
        echo "$(basename "$f"): FAILED"
        grep -m1 -E "ERROR: AddressSanitizer|runtime error|SUMMARY" "$b/last.log" || tail -n 2 "$b/last.log"
    else
        cat "$b/last.log"
    fi
done
