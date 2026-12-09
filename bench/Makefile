CC ?= cc
CFLAGS ?= -O2 -Wall
CAPTURES ?= data/rxq3.flows data/rxq17-32q.flows

flowtab: flowtab.c ../src/uthash.h
	$(CC) $(CFLAGS) -I../src -o $@ flowtab.c

run: flowtab
	@for f in $(CAPTURES); do echo "## $$f"; ./flowtab $$f || exit 1; done

check: flowtab.c ../src/uthash.h
	$(CC) -O1 -g -DHASH_DEBUG=1 -I../src -o flowtab-debug flowtab.c
	./flowtab-debug data/rxq3.flows 20000 7 1000 4000

clean:
	rm -f flowtab flowtab-debug

.PHONY: run check clean
