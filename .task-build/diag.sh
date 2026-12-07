#!/bin/bash
echo "TMPDIR=[$TMPDIR]"
echo "--- mktemp -d with env TMPDIR:"
TMPDIR="$PWD/.task-build/tmp" mktemp -d
echo "rc=$?"
echo "--- mktemp -d with explicit template under repo:"
mktemp -d "$PWD/.task-build/tmp/t.XXXXXX"
echo "rc=$?"
echo "--- which via bash builtin:"
type -a mktemp
echo "--- uname:"
uname -a
