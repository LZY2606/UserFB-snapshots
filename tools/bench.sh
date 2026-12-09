#!/bin/bash
# 随机权重小模型上的两种负载：长提示词 + 短续写、短提示词 + 长续写。
# 用法（仓库根目录）：bash tools/bench.sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p out
cc -O3 -o run run.c -lm
cc -O2 -o out/mkmodel tools/mkmodel.c -lm
[ -f out/bench128.bin ] || out/mkmodel out/bench128.bin 128 384 4 8 4 32000 2048 7

measure() {
    local name=$1; shift
    local err
    err=$(mktemp)
    /usr/bin/time -l ./run out/bench128.bin "$@" > out/$name.txt 2> "$err"
    local ins rss tps
    ins=$(awk '/instructions retired/ {print $1}' "$err")
    rss=$(awk '/maximum resident set size/ {print $1}' "$err")
    tps=$(awk -F': ' '/achieved tok\/s/ {print $2}' "$err")
    printf '%-12s instructions=%s max_rss=%s tok/s=%s md5=%s\n' "$name" "${ins:-?}" "${rss:-?}" "${tps:-?}" "$(md5 -q out/$name.txt 2>/dev/null || md5sum out/$name.txt | cut -d' ' -f1)"
    rm -f "$err"
}

measure long_prompt -t 1.0 -p 1.0 -s 3 -n 760 -i "$(cat tools/prompt_long.txt)"
measure generate    -t 1.0 -p 1.0 -s 3 -n 400 -i "Once upon a time"
