#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
inputs=task_support/baseline.c
{ printf '#ifndef SOUNDPIPE_H\n#define SOUNDPIPE_H\n'; cat h/base.h h/ftbl.h h/randmt.h h/sndwarp.h; printf '#endif\n'; } > "$out/soundpipe.h"
cc -std=gnu99 -DNO_LIBSNDFILE -DSPFLOAT=float -I"$out" $inputs modules/base.c modules/ftbl.c modules/randmt.c modules/sndwarp.c -lm -o "$out/check"
"$out/check"
