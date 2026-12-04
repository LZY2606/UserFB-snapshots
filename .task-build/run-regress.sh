#!/bin/bash
cd "$(dirname "$0")/.."
REG=.task-build/regress
OUT=.task-build/tmp/out.txt
fail=0; total=0
check() {
  local ok=1
  $REG test/media/$1 $2 $3 > "$OUT" 2>&1 || ok=0
  if [ "$ok" = 1 ] && diff --unified --strip-trailing-cr "test/media/$1.ok" "$OUT" >/dev/null; then :; else echo "FAIL $1 [$2 $3]"; fail=$((fail+1)); fi
  total=$((total+1))
}
for io_flag in "" "-s"; do
  for f in seek.webm bug603918.webm detodos.webm split.webm demo_short.webm seek_sub.webm dancer1.webm dancer1rb.webm seek_encrypted.webm subsample_encrypted.webm bug1480003.webm bug1539686.webm bug1592193.webm issue76.webm bug2020502.webm projection.webm hdr10.webm bug2045549.webm zerolen_default.webm zerolen_audio.webm zerolen_display.webm zerolen_repeat.webm zerolen_blockaddid.webm pcm.mkv; do
    check "$f" "$io_flag" ""
    check "$f" "$io_flag" "-r"
  done
  check bug1200148.webm "$io_flag" "-l"
  check seek.webm "$io_flag" "-o 512"
  check seek.webm "$io_flag" "-R"
done
echo "REGRESS total=$total fail=$fail"
exit $fail
