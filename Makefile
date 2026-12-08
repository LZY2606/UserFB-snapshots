GO ?= go

.PHONY: build test crash-replay

build:
	$(GO) build ./...

test:
	$(GO) vet ./...

# power-loss replay: write, tear the in-flight batch, recover, append, reopen
crash-replay:
	$(GO) run ./cmd/walcrash -v -min 600 -max 4000 $(ARGS)
