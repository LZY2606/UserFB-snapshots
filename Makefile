# Decode every file under samples/ and print one line per file:
# status, decoded sample count, PCM hash, heap allocations (count / KiB requested) and CPU time.
# Built like our fuzz/regression jobs: release mode with integer overflow checks on.

SAMPLES ?= samples/*.ogg

.PHONY: scan
scan:
	RUSTFLAGS="-C overflow-checks=on" cargo build --release --example scan
	./target/release/examples/scan $(SAMPLES)
