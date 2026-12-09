#!/bin/sh
# Replays the sample streams through the C decoder built with ASan/UBSan.
# usage: sh tools/stream_replay/run.sh [file.br ...]   (run from the repository root)
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/stream_replay.XXXXXX")
trap 'rm -rf "$work"' EXIT
CC=${CC:-cc}
$CC -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I"$root/c/include" -I"$root/c" \
  "$root"/c/common/*.c "$root"/c/dec/*.c "$root/tools/stream_replay/replay.c" \
  -o "$work/replay" || exit 2
if [ $# -eq 0 ]; then
  set -- "$root"/tools/stream_replay/samples/*.br
fi
rc=0
for f in "$@"; do
  for sizes in "65536 65536" "1 4096" "7 13"; do
    # shellcheck disable=SC2086
    "$work/replay" "$f" $sizes || rc=1
  done
done
exit $rc
