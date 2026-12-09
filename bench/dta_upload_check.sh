#!/usr/bin/env bash
# 上传通道的 dta 读取回放：生成一份带大量 strL 的样本和几份坏样本，
# 分别用 -O2（统计堆峰值与经 IO 回调读取的字节数）和 ASan/UBSan 构建读一遍。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMPBASE="${TMPDIR:-/tmp}"
OUT="$(mktemp -d "${TMPBASE%/}/dta_check.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
LIB="$(ls "$ROOT"/src/*.c "$ROOT"/src/stata/*.c)"
cc -O2 -dynamiclib "$ROOT/bench/heapcount.c" -o "$OUT/libhqmem.dylib" -install_name "$OUT/libhqmem.dylib"
cc -w -O2 -I"$ROOT/src" $LIB "$ROOT/bench/mkdta.c" -liconv -o "$OUT/mkdta"
cc -w -O2 -I"$ROOT/src" $LIB "$ROOT/bench/dta_probe.c" -liconv -L"$OUT" -lhqmem -o "$OUT/probe_o2"
cc -w -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -DNO_HQMEM -I"$ROOT/src" $LIB "$ROOT/bench/dta_probe.c" -liconv -o "$OUT/probe_asan"

"$OUT/mkdta" "$OUT/survey_118.dta" 118 3000 3 1300000 1000 12000 42
"$OUT/mkdta" "$OUT/small_119.dta" 119 30 2 800 20 300 43 L
python3 - "$OUT" <<'PY'
import sys, struct
o = sys.argv[1]; d = open(o + '/small_119.dta', 'rb').read()
k = d.find(b'<K>') + 3
for name, v in (('many_vars', 40_000_000), ('neg_vars', 0xfffffff0)):
    b = bytearray(d); b[k:k+4] = struct.pack('<I', v); open('%s/bad_%s.dta' % (o, name), 'wb').write(b)
i = d.find(b'<map>'); strls = struct.unpack_from('<Q', d, i + 5 + 80)[0]
open(o + '/bad_cut_strls.dta', 'wb').write(d[:strls + 40])
PY
export ASAN_OPTIONS=detect_leaks=0:max_allocation_size_mb=1024 MallocNanoZone=0
printf '%-22s %-6s %s\n' file mode result
for f in survey_118 small_119; do
  for m in full meta; do printf '%-22s %-6s %s\n' $f $m "$("$OUT/probe_o2" "$OUT/$f.dta" $m)"; done
done
for f in bad_many_vars bad_neg_vars bad_cut_strls; do
  printf '%-22s %-6s %s\n' $f o2 "$("$OUT/probe_o2" "$OUT/$f.dta" full)"
  if r="$("$OUT/probe_asan" "$OUT/$f.dta" full 2>"$OUT/err.txt")"; then
    printf '%-22s %-6s %s\n' $f asan "$r"
  else
    printf '%-22s %-6s CRASH %s\n' $f asan "$(grep -m1 -o 'ERROR: [A-Za-z]*Sanitizer: [a-z-]*' "$OUT/err.txt" || echo exit=$?)"
  fi
done
