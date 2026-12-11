#!/bin/sh
# Convert the upload samples to WAV the way the ingest job does and print what came out.
set -u
cd "$(dirname "$0")/.."
B=$(mktemp -d)
trap 'rm -rf "$B"' EXIT
cc -std=gnu99 -O2 qoaconv.c -o "$B/qoaconv" -lm || exit 1
cc -std=gnu99 -O1 -g -fsanitize=address,undefined qoaconv.c -o "$B/qoaconv_san" -lm || exit 1
python3 tools/mksamples.py "$B/qoaconv" "$B/samples" || exit 1

for f in talk_ok talk_cut music_remux music_damaged; do
	q="$B/samples/$f.qoa"
	declared=$(python3 -c 'import sys;b=open(sys.argv[1],"rb").read();print(int.from_bytes(b[4:8],"big"))' "$q")
	rm -f "$B/out.wav"
	"$B/qoaconv_san" "$q" "$B/out.wav" >/dev/null 2>"$B/err"
	rc=$?
	if [ -f "$B/out.wav" ]; then
		got=$(python3 -c 'import os,sys;print((os.path.getsize(sys.argv[1])-44)//(open(sys.argv[2],"rb").read()[8]*2))' "$B/out.wav" "$q")
	else
		got=-
	fi
	san=$(grep -m1 -E 'runtime error|AddressSanitizer' "$B/err" | sed 's/^.*: runtime error/runtime error/' | cut -c1-90)
	printf '%-14s exit=%d  declared=%-8s wav_samples=%-8s %s\n' "$f" "$rc" "$declared" "$got" "$san"
done

echo "== long_take.qoa -> wav (-O2)"
/usr/bin/time -l "$B/qoaconv" "$B/samples/long_take.qoa" "$B/long.wav" 2>&1 | grep -E 'samplerate|maximum resident' | sed 's/^ *//'
