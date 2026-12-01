mktemp() {
  local d=0
  if [ "${1:-}" = "-d" ]; then d=1; shift; fi
  if [ $d -eq 1 ]; then /usr/bin/mktemp -d "$TASK_TMP/tmp.XXXXXX"; else /usr/bin/mktemp "$TASK_TMP/tmp.XXXXXX"; fi
}
export -f mktemp
export TASK_TMP
