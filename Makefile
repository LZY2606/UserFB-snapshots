CC ?= cc
CFLAGS ?= -O3

build/bench_sparse: scripts/bench_sparse.c $(wildcard include/simsimd/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -Iinclude scripts/bench_sparse.c -o $@ -lm

.PHONY: bench-sparse clean
bench-sparse: build/bench_sparse
	./build/bench_sparse

clean:
	rm -rf build
