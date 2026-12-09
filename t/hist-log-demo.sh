#!/usr/bin/env bash
#
# Run fio with --write_hist_log against the null engine and compare what the
# histogram logs add up to with the json+ summary of the same run.
#
# Usage: t/hist-log-demo.sh [log_hist_msec] [numjobs] [runtime_s]
#
# Needs a built ./fio in the source root and python3.
#
set -eu

msec=${1:-500}
jobs=${2:-3}
runtime=${3:-2}

root="$(cd "$(dirname "$0")/.." && pwd)"
fio="$root/fio"
[ -x "$fio" ] || { echo "build fio first (./configure && make fio)"; exit 1; }

work="$(mktemp -d "${TMPDIR:-/tmp}/fio-histdemo.XXXXXX")"
trap 'rm -rf "$work"' EXIT
cd "$work"

run() {
	local tag=$1; shift
	if [ "$(uname)" = Darwin ]; then
		/usr/bin/time -l "$fio" "$@" 2> "$tag.time" > /dev/null
		rss=$(awk '/maximum resident set size/ {print int($1/1024)}' "$tag.time")
	else
		/usr/bin/time -v "$fio" "$@" 2> "$tag.time" > /dev/null
		rss=$(awk -F: '/Maximum resident set size/ {print int($2)}' "$tag.time")
	fi
	echo "$rss"
}

common="--ioengine=null --thread --bs=4k --iodepth=8 --rw=randrw --group_reporting --output-format=json+"

echo "== time based: numjobs=$jobs runtime=${runtime}s log_hist_msec=$msec"
rss=$(run tb --name=tb $common --size=1g --time_based --runtime="$runtime" \
	--numjobs="$jobs" --write_hist_log=tb --log_hist_msec="$msec" --output=tb.json)
echo "   fio peak RSS: ${rss} KiB"

echo "== short job: 4096 ios, log_hist_msec=$msec"
run sj --name=sj $common --size=16m --numjobs=1 --write_hist_log=sj \
	--log_hist_msec="$msec" --output=sj.json > /dev/null

echo "== fine windows: numjobs=4 runtime=2s log_hist_msec=2"
rss=$(run fw --name=fw $common --size=1g --time_based --runtime=2 \
	--numjobs=4 --write_hist_log=fw --log_hist_msec=2 --output=fw.json)
echo "   fio peak RSS: ${rss} KiB"
rss=$(run nh --name=nh $common --size=1g --time_based --runtime=2 \
	--numjobs=4 --output=nh.json)
echo "   same run without hist log: ${rss} KiB"

python3 - "$work" <<'EOF'
import glob, json, os, sys
os.chdir(sys.argv[1])
for tag in ("tb", "sj", "fw"):
    d = json.load(open(tag + ".json"))
    job = d["jobs"][0]
    want = {0: job["read"]["total_ios"], 1: job["write"]["total_ios"]}
    got = {0: 0, 1: 0}
    rows = 0
    for f in sorted(glob.glob(tag + "_clat_hist.*.log")):
        for line in open(f):
            v = [int(x) for x in line.split(",")]
            got[v[1]] = got.get(v[1], 0) + sum(v[3:])
            rows += 1
    print(f"[{tag}] hist rows={rows}  read: json+ {want[0]} vs hist {got[0]}"
          f"  write: json+ {want[1]} vs hist {got[1]}")
EOF
