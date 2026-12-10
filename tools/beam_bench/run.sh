#!/usr/bin/env bash
# Build the CPU library and the beam-search benchmark, create a small local
# model, then decode the same prompts with growing output lengths.
#
#   tools/beam_bench/run.sh [build_dir]
#
# Environment: JOBS (default 4), LENGTHS (default "96 192 384").
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
build="${1:-$root/build-bench}"
jobs="${JOBS:-4}"
lengths="${LENGTHS:-96 192 384}"

case "$(uname -s)" in
  Darwin) blas=(-DWITH_ACCELERATE=ON); link=(-framework Accelerate);;
  *)      blas=(-DWITH_OPENBLAS=ON);   link=(-lopenblas -lpthread);;
esac

mkdir -p "$build"
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DWITH_MKL=OFF "${blas[@]}" \
  -DOPENMP_RUNTIME=NONE -DBUILD_CLI=OFF -DBUILD_SHARED_LIBS=OFF >"$build/cmake.log"
cmake --build "$build" --target ctranslate2 -j "$jobs" >"$build/build.log"
extra=()
[ -f "$build/third_party/cpu_features/libcpu_features.a" ] && extra+=("$build/third_party/cpu_features/libcpu_features.a")
c++ -std=c++17 -O2 -w -I"$root/include" -I"$root/third_party/spdlog/include" \
  "$here/beam_bench.cc" -o "$build/beam_bench" "$build/libctranslate2.a" ${extra[@]+"${extra[@]}"} "${link[@]}"

model="$build/model"
[ -f "$model/model.bin" ] || python3 -B "$here/make_model.py" "$model"

export VECLIB_MAXIMUM_THREADS=1 OPENBLAS_NUM_THREADS=1
for n in $lengths; do
  "$build/beam_bench" "$model" --prompts 16 --batch 8 --beam 4 --max-length "$n"
done
