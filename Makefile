all:
	go build -ldflags="-s -w"  -o prefetch cmd/*.go

gen:
	binparsegen conversion.spec.yaml  > prefetch_gen.go

test:
	go test ./...

windows:
	GOOS=windows GOARCH=amd64 go build  -ldflags="-s -w" -o prefetch.exe cmd/*.go

# Batch-scan the bundled sample files plus the damaged ones collected from the field.
scan:
	go run ./examples/scan test_data/Prefetch/Prefetch.Test/TestFiles/*/*.pf testdata/damaged/*.pf
