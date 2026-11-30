#!/bin/bash
set -euo pipefail
mode=$1
mkdir -p ".task-build/obj-$mode"
flags=(-std=c11 -O2 -Iinclude -Isrc -I.)
if [[ $mode == target ]]; then
 test -s src/lc3_multi.c
 test -s include/lc3_multi.h
 flags+=(-DLC3_MULTI_TESTING=1)
fi
for unit in attdet bits bwdet energy lc3 ltpf mdct plc sns spec tables tns; do
 case $unit in
  mdct) cc "${flags[@]}" -Dlc3_mdct_forward=task_real_mdct_forward -c src/mdct.c -o ".task-build/obj-$mode/mdct.o" ;;
  ltpf) cc "${flags[@]}" -Dlc3_ltpf_analyse=task_real_ltpf_analyse -c src/ltpf.c -o ".task-build/obj-$mode/ltpf.o" ;;
  *) cc "${flags[@]}" -c "src/$unit.c" -o ".task-build/obj-$mode/$unit.o" ;;
 esac
done
cc "${flags[@]}" -c task_support/counters.c -o ".task-build/obj-$mode/task_counters.o"
if [[ $mode == target ]]; then
 cc "${flags[@]}" -include include/lc3_multi.h -c src/lc3_multi.c -o .task-build/obj-target/lc3_multi.o
else
 cc "${flags[@]}" task_support/witness.c .task-build/obj-baseline/*.o -lm -o .task-build/baseline
fi
