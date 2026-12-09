# Build qpack-replay against the in-tree decoder.  lsqpack.c is compiled
# with its allocator routed through the accounting wrappers in
# qpack-replay.c so the decoder's own heap use can be reported.

TOP     ?= ../..
CC      ?= cc
CFLAGS  ?= -O2 -g
ACCT    = -Dmalloc=qr_malloc -Drealloc=qr_realloc -Dfree=qr_free -Dcalloc=qr_calloc
INC     = -I$(TOP) -I$(TOP)/deps/xxhash

qpack-replay: qpack-replay.c lsqpack-acct.o xxhash.o
	$(CC) $(CFLAGS) $(INC) -o $@ qpack-replay.c lsqpack-acct.o xxhash.o

lsqpack-acct.o: $(TOP)/lsqpack.c $(TOP)/lsqpack.h $(TOP)/huff-tables.h
	$(CC) $(CFLAGS) $(INC) $(ACCT) -c -o $@ $(TOP)/lsqpack.c

xxhash.o: $(TOP)/deps/xxhash/xxhash.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -rf qpack-replay qpack-replay.dSYM *.o

.PHONY: clean
