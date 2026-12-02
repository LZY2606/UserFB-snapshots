#!/bin/bash
set -euo pipefail
mode=$1
for variant in float fixed; do
 flags=(-std=c99 -O2 -Iinclude -Ilibspeex -I. -DVAR_ARRAYS -DEXPORT=)
 if [[ $variant == fixed ]]; then flags+=(-DFIXED_POINT); else flags+=(-DFLOATING_POINT); fi
 if [[ $mode == target ]]; then flags+=(-DTASK_QMF_OBSERVE=1); fi
 mkdir -p ".task-build/obj-$mode-$variant"
 for unit in cb_search exc_10_32_table exc_8_128_table filters gain_table hexc_table high_lsp_tables lsp ltp speex stereo vbr vq bits exc_10_16_table exc_20_32_table exc_5_256_table exc_5_64_table gain_table_lbr hexc_10_32_table lpc lsp_tables_nb modes modes_wb nb_celp quant_lsp sb_celp speex_callbacks speex_header window; do
  cc "${flags[@]}" -c "libspeex/$unit.c" -o ".task-build/obj-$mode-$variant/$unit.o"
 done
 if [[ $mode == baseline ]]; then cc "${flags[@]}" task_support/baseline.c .task-build/obj-baseline-$variant/*.o -lm -o .task-build/baseline-$variant; fi
done
