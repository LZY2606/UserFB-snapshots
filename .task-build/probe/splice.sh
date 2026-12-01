#!/bin/bash
set -euo pipefail
cd /Users/lzy/pro/UserFB/workspace/Z20027/attempts/20261201T212758814070Z/repo
tmp="$TMPDIR/rc_cases_spliced.c"
{
  sed -n '1,327p' tests/rc_cases.c
  cat tests/rc_cases_impl.h
  sed -n '329,$p' tests/rc_cases.c
} > "$tmp"
mv "$tmp" tests/rc_cases.c
rm -f tests/rc_cases_impl.h
