GO ?= go

.PHONY: test kill-prune prune-window

test:
	$(GO) test ./...

# SIGKILL a process at random points while it moves the table tail forward,
# then reopen whatever is left on disk.
kill-prune:
	FREEZER_LOG=off $(GO) test -count=1 -run '^TestPruneKill$$' -v ./core/rawdb

# Rolling-window workload (append, prune the tail, sync every 50 batches);
# prints appended bytes, elapsed time and the bytes the process wrote.
prune-window:
	FREEZER_LOG=off python3 scripts/write-bytes.py
