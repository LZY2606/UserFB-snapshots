#!/usr/bin/env bash
set -euo pipefail
path=task_support/scene_rotation_test.c
if [[ "$1" == target ]]; then
  if [[ ! -s "$path" ]]; then
    echo "missing target regression: $path" >&2
    exit 2
  fi
  bash task_support/verify.sh "$path"
  exit
fi
if [[ "$1" != baseline ]]; then
  exit 2
fi
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
cc -std=c11 -DMA_NO_DEVICE_IO -DMA_NO_DECODING -DMA_NO_ENCODING -I. task_support/graph_base.c miniaudio.c -lm -lpthread -o "$build/probe"
"$build/probe"
