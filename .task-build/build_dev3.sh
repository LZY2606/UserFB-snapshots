#!/bin/bash
set -e
REPO=/Users/lzy/pro/UserFB/workspace/RE20261207BRE20261129GZ1694/attempts/20261207T160202556397Z/repo
DEV=/private/tmp/claude-501/deblock_dev
cc -std=c99 -O1 -g -I"$REPO" -I"$REPO/src" -I"$REPO/tests" \
  "$DEV/dev3.c" "$REPO/tests/deblock_ref.c" "$REPO/src/"*.c \
  -o "$DEV/dev3"
"$DEV/dev3"
