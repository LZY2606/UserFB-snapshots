#!/bin/sh
#
# Read the sample IPP messages the way a non-blocking server does (data
# arriving in pieces) and compare with a single read of the same bytes.
#
# Copyright © 2021-2026 by OpenPrinting.
#
# Licensed under Apache License v2.0.  See the file "LICENSE" for more
# information.
#

cd "$(dirname "$0")/.." || exit 1

if test ! -f samples/printer-attrs.ipp; then
	mkdir -p samples
	./tools/mkipp printer-attrs samples/printer-attrs.ipp 12 17 || exit 1
	./tools/mkipp get-jobs samples/get-jobs.ipp 4 || exit 1
	./tools/mkipp print-job samples/print-job.ipp 2 || exit 1
fi

status=0
for args in "--chunk 65536" "--random 1-1460 --seed 3" "--random 1-64 --seed 3" "--chunk 1"; do
	echo "### ippchunk $args"
	./tools/ippchunk $args samples/printer-attrs.ipp samples/get-jobs.ipp samples/print-job.ipp || status=1
	echo ""
done

exit $status
