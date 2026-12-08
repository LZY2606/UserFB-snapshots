.PHONY: build test restart-catchup

build:
	go build -mod=vendor ./...

test:
	go test -mod=vendor -count=1 .

# Restart litestream after the application checkpointed on its own; prints the
# catch-up time and verifies a restore of the replica against the live db.
restart-catchup:
	go run -mod=vendor ./cmd/restart-catchup -bulk 96 -checkpoint restart
