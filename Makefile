DEBUG?= -g -ggdb
CFLAGS?= -O2 -Wall -W -std=c99
LDFLAGS= -lm

# Uncomment the following two lines for coverage testing
#
# CFLAGS+=-fprofile-arcs -ftest-coverage
# LDFLAGS+=-lgcov

all: rax-test rax-oom-test

rax.o: rax.h
rax-test.o: rax.h
rax-oom-test.o: rax.h

rax-test: rax-test.o rax.o rc4rand.o crc16.o
	$(CC) -o $@ $^ $(LDFLAGS) $(DEBUG)

rax-oom-test: rax-oom-test.o rax.o
	$(CC) -o $@ $^ $(LDFLAGS) $(DEBUG)

.c.o:
	$(CC) -c $(CFLAGS) $(DEBUG) $<

# Allocator traffic benchmark: rax.c is rebuilt with the counting allocator
# hooked in through RAX_MALLOC_INCLUDE (see rax_malloc.h).
bench/raxload: rax.c rax.h bench/raxload.c bench/countalloc.c bench/countalloc.h
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L '-DRAX_MALLOC_INCLUDE="bench/countalloc.h"' -o $@ rax.c bench/raxload.c bench/countalloc.c $(LDFLAGS)

bench: bench/raxload
	./bench/raxload $(BENCH_ARGS)

.PHONY: all bench clean

clean:
	rm -f rax-test rax-oom-test bench/raxload *.gcda *.gcov *.gcno *.o
