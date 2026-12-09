#!/bin/sh
# Build lha (plain and ASan/UBSan), generate sample archives and show
# (1) the instruction count for testing a ~3 MB -lh7- archive and
# (2) what the sanitizer build says about two damaged archives.
set -e
cd "$(dirname "$0")/.."
sh scripts/build.sh build/lha
sh scripts/build.sh build/lha-asan -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
python3 scripts/make_samples.py build/samples

echo "== lha -t build/samples/sample_lh7.lzh"
/usr/bin/time -l build/lha -t build/samples/sample_lh7.lzh 2>&1 >/dev/null | grep -E "instructions retired|real"
build/lha -t build/samples/small_lh5.lzh | tr '\r' '\n' | tail -1

for f in user_report1 user_report2; do
	echo "== lha-asan -t build/samples/$f.lzh"
	build/lha-asan -t build/samples/$f.lzh 2>&1 | grep -E -m1 "AddressSanitizer|runtime error|Tested|CRC error" || true
done
