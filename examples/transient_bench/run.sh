#!/usr/bin/env bash
# Transient benchmark: one compute_temp call per sampling interval with a
# bursty power trace (idle / nominal / burst), the way a cycle-level
# simulator drives the library. Prints the CPU time of every case.
# tbench takes the same arguments as hotspot (see tbench.c).
# Build HotSpot first with `make` in the repository root.
set -e
cd "$(dirname "$0")"
HERE="$(pwd)"
ROOT="$HERE/../.."
[ -f "$ROOT/libhotspot.a" ] || { echo "libhotspot.a not found, run make in the repository root first" >&2; exit 1; }
cc -O3 -DVERBOSE=1 -DMATHACCEL=0 -DSUPERLU=0 -I"$ROOT" -o tbench tbench.c "$ROOT/libhotspot.a" -lm 2>/dev/null
HS="$HERE/tbench"
mkdir -p outputs
E1="$HERE/../example1"

run() {
  local label="$1"; shift
  local t
  t=$("$@" 2>&1 >/dev/null | sed -n 's/^transient compute_temp cpu: //p')
  printf '%-40s %s\n' "$label" "$t"
}

run "block, dt=1e-4 s, 300 samples" \
  "$HS" -c "$E1/example.config" -f "$E1/ev6.flp" -materials_file "$E1/example.materials" \
  -p bench_ev6_300.ptrace -model_type block -sampling_intvl 1e-4 -o outputs/block_1e4.ttrace
run "block, dt=1e-5 s, 1000 samples" \
  "$HS" -c "$E1/example.config" -f "$E1/ev6.flp" -materials_file "$E1/example.materials" \
  -p bench_ev6_1000.ptrace -model_type block -sampling_intvl 1e-5 -o outputs/block_1e5.ttrace
run "grid 32x32, dt=1e-4 s, 200 samples" \
  "$HS" -c "$E1/example.config" -f "$E1/ev6.flp" -materials_file "$E1/example.materials" \
  -p bench_ev6_200.ptrace -model_type grid -grid_rows 32 -grid_cols 32 -sampling_intvl 1e-4 \
  -o outputs/grid32_1e4.ttrace
( cd ../example3 && run "3D stack (lcf, detailed_3D), dt=1e-4 s" \
  "$HS" -c example.config -grid_layer_file example.lcf -materials_file example.materials \
  -model_type grid -detailed_3D on -grid_rows 32 -grid_cols 32 -sampling_intvl 1e-4 \
  -p "$HERE/bench_stack.ptrace" -o "$HERE/outputs/stack_1e4.ttrace" )
