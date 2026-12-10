# Standalone build of the C library plus the background check tool.
# Usage (from the repository root):  make -C tools check
CC ?= cc
CFLAGS ?= -O2 -g
SRCS = $(wildcard ../src/*.c)

bkgcheck: bkgcheck.c $(SRCS) ../src/sep.h ../src/sepcore.h
	$(CC) $(CFLAGS) -I../src -o $@ bkgcheck.c $(SRCS) -lm

check: bkgcheck
	./bkgcheck

clean:
	rm -f bkgcheck

.PHONY: check clean
