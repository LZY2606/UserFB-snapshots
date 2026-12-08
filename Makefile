.PHONY: replay test

replay:
	go test -count=1 -run TestStreamReplay -v ./llms/openai/internal/openaiclient/

test:
	go test ./...
