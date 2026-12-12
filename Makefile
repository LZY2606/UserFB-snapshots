.PHONY: all test ci bench format fuzz readme damaged

all: format test

test:
	go test ./...

ci:
	go test -tags ci ./...

bench:
	go test -bench . github.com/alicebob/sqlittle/db

format:
	go fmt

fuzz:
	go get -v github.com/dvyukov/go-fuzz/...

	rm -f sqlittle-fuzz.zip
	go-fuzz-build github.com/alicebob/sqlittle/db
	mkdir -p workdir
	cp -r corpus workdir
	go-fuzz -bin=sqlittle-fuzz.zip -workdir=workdir

# read the damaged sample files in testdata/damaged/
damaged:
	go build -o ./bin/sqlittle-dump ./cmd/sqlittle-dump
	for f in testdata/damaged/*.sqlite; do ./bin/sqlittle-dump $$f || true; done
