#!/bin/sh
# Fetch a few tiles from an archive whose download stopped part way.
set -u
cd "$(dirname "$0")/../.." || exit 1
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
go build -o "$work/pmtiles" . || exit 1
archive=examples/damaged/cut-download.pmtiles
for zxy in "3 1 5" "7 23 123" "7 119 19"; do
	set -- $zxy
	"$work/pmtiles" tile "$archive" "$1" "$2" "$3" >"$work/out" 2>"$work/err"
	rc=$?
	echo "tile $1/$2/$3: exit=$rc stdout_bytes=$(wc -c <"$work/out" | tr -d ' ')"
	head -n 2 "$work/err"
done
