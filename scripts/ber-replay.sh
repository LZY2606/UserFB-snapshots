#!/usr/bin/env bash
# 回放 testdata/ber 下的报文：先打印解析结果，再分别统计每个文件反复解析 50 次的指令数。
set -euo pipefail
cd "$(dirname "$0")/.."
cargo build --offline --release --example ber_replay >/dev/null 2>&1 || cargo build --offline --release --example ber_replay
bin=target/release/examples/ber_replay
files=("${@:-testdata/ber/*.ber}")
[ $# -gt 0 ] || files=(testdata/ber/*.ber)
"$bin" "${files[@]}"
echo
for f in "${files[@]}"; do
  kb=$(( ($(wc -c < "$f") + 1023) / 1024 ))
  ins=$( { /usr/bin/time -l "$bin" "$f" --repeat 50 >/dev/null; } 2>&1 | awk '/instructions retired/ {print $1}')
  if [ -n "$ins" ]; then
    echo "$f  x50  instructions=$ins  per_KB=$(( ins / kb / 50 ))"
  fi
done
