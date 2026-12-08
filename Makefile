GO ?= go

.PHONY: crash-replay wal-throughput test

# kill -9 right after every acknowledged WriteSync, restart, replay the height
crash-replay:
	$(GO) test ./consensus -run TestWALCrashReplay -count=1 -v

# heights/s with real fsync, reported in blocks of 8 heights
wal-throughput:
	$(GO) test ./consensus -run TestWALWriteThroughput -count=1 -v

test:
	$(GO) vet ./...
	$(GO) test ./... -count=1
