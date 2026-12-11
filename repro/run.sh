#!/usr/bin/env bash
# 构建并运行卷积网训练/推理耗时观察程序
set -e
cd "$(dirname "$0")/.."
${CC:-cc} -O2 -DHAVE_PTHREAD -I. repro/conv_bench.c kautodiff.c kann.c -lm -lpthread -o repro/conv_bench
./repro/conv_bench
