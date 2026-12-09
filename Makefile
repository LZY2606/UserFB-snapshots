CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra

.PHONY: snapbench test

# Snapshot-store replay: prints allocator traffic, item clones and compares.
snapbench: btree.c btree.h bench/snapbench.c
	$(CC) $(CFLAGS) -o bench/snapbench.out btree.c bench/snapbench.c
	./bench/snapbench.out

test:
	bash tests/run.sh
