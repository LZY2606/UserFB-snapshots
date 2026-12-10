# Offline replay of statsd traffic through the statsite aggregation core.
ROOT    := ../..
CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu99 -I$(ROOT)/src -I$(ROOT)/deps/murmurhash
SRCS    := replay.c \
           $(ROOT)/src/metrics.c $(ROOT)/src/timer.c $(ROOT)/src/counter.c \
           $(ROOT)/src/cm_quantile.c $(ROOT)/src/heap.c $(ROOT)/src/hashmap.c \
           $(ROOT)/src/set.c $(ROOT)/src/hll.c $(ROOT)/src/hll_constants.c \
           $(ROOT)/src/radix.c $(ROOT)/deps/murmurhash/MurmurHash3.c

statsite-replay: $(SRCS) $(wildcard $(ROOT)/src/*.h)
	$(CC) $(CFLAGS) -o $@ $(SRCS) -lm

clean:
	rm -f statsite-replay

.PHONY: clean
