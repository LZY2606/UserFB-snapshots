#!/bin/sh
# usage: replay.sh <telnet-replay binary> <capture>
bin=$1
cap=$2
status=0

digest() { sed -n 's/.*digest=\([0-9a-f]*\).*/\1/p' | head -n 1; }

run() { # label, args...
	label=$1; shift
	out=$("$bin" "$@" "$cap") || exit 2
	printf '%-16s %s\n' "$label" "$out" | sed '2s/^/                 /' >&2
	printf '%s\n' "$out" | digest
}

for flags in "" "-n"; do
	ref=$(run "whole $flags" $flags)
	for how in "-r 512 -s 7" "-r 16 -s 3" "-c 1"; do
		got=$(run "$how $flags" $flags $how)
		if [ "$got" = "$ref" ]; then
			echo "  -> events match whole ($how $flags)" >&2
		else
			echo "  -> events DIFFER from whole ($how $flags)" >&2
			status=1
		fi
	done
done
exit $status
